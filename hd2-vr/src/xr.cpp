/* OpenXR: instance, session on the game's D3D12 device and queue, controller actions, the frame loop and the game's
 * pacing.
 *
 * The frame loop: the render thread (Present) copies each finished frame into a texture of ours, with the head pose it
 * was rendered with; a thread of our own waits for the headset (xrWaitFrame) and submits the newest copy every headset
 * frame, as a projection layer at the pose it was rendered with, plus quad layers (the arm pad, the keypad, the
 * hologram, the stim, the fingertip, the vignette, the laser). Nothing in the game waits for the headset there.
 *
 * The pacing (frame_lock): after each render step the game thread waits until its next frame is due - one game frame
 * per headset frame (or per second one), started so that its image is ready just before the headset takes it. The
 * frames shown are then evenly spaced in game time (an unlocked game at 62 against a 45 Hz headset showed frames 16 or
 * 33 ms apart: the world juddered as you moved).
 *
 * Game thread (XrSample, from the body pass / Tick): actions synced, head and hands located at the time the frame will
 * be on the display - measured: each frame shown tells how far ahead its pose should have been. */
#include "common.h"

/* ---------------------------------------------------------------------------------------------------------------- */
/* Function pointers */

static HMODULE g_loader;
static PFN_xrGetInstanceProcAddr g_xrGetProc;
#define XR_FN(name) static PFN_##name p_##name;
XR_FN(xrCreateInstance) XR_FN(xrDestroyInstance) XR_FN(xrGetSystem) XR_FN(xrCreateSession) XR_FN(xrDestroySession)
XR_FN(xrBeginSession) XR_FN(xrEndSession) XR_FN(xrPollEvent) XR_FN(xrCreateReferenceSpace) XR_FN(xrDestroySpace)
XR_FN(xrLocateSpace) XR_FN(xrWaitFrame) XR_FN(xrBeginFrame) XR_FN(xrEndFrame) XR_FN(xrEnumerateSwapchainFormats)
XR_FN(xrCreateSwapchain) XR_FN(xrDestroySwapchain) XR_FN(xrEnumerateSwapchainImages) XR_FN(xrAcquireSwapchainImage)
XR_FN(xrWaitSwapchainImage) XR_FN(xrReleaseSwapchainImage) XR_FN(xrEnumerateInstanceExtensionProperties)
XR_FN(xrGetSystemProperties) XR_FN(xrResultToString) XR_FN(xrGetD3D12GraphicsRequirementsKHR)
XR_FN(xrStringToPath) XR_FN(xrCreateActionSet) XR_FN(xrDestroyActionSet) XR_FN(xrCreateAction)
XR_FN(xrSuggestInteractionProfileBindings) XR_FN(xrAttachSessionActionSets) XR_FN(xrSyncActions)
XR_FN(xrGetActionStateFloat) XR_FN(xrGetActionStateBoolean) XR_FN(xrGetActionStateVector2f) XR_FN(xrGetActionStatePose)
XR_FN(xrCreateActionSpace) XR_FN(xrApplyHapticFeedback) XR_FN(xrLocateViews) XR_FN(xrEnumerateViewConfigurationViews)
XR_FN(xrGetCurrentInteractionProfile) XR_FN(xrPathToString) XR_FN(xrGetInstanceProperties)
static bool g_frameExt; /* the runtime has XR_VALVE_frame_controller_interaction (the Steam Frame's controllers) */

/* ---------------------------------------------------------------------------------------------------------------- */
/* State */

static XrInstance g_instance = XR_NULL_HANDLE;
static XrSystemId g_system = XR_NULL_SYSTEM_ID;
static XrSession g_session = XR_NULL_HANDLE;
static XrSpace g_local = XR_NULL_HANDLE, g_view = XR_NULL_HANDLE, g_floor = XR_NULL_HANDLE; /* g_floor: the room's own space, its origin on the floor */
static XrSessionState g_state = XR_SESSION_STATE_UNKNOWN;
static bool g_running;
static volatile LONG g_failed;
static volatile LONG g_active;
static volatile LONG g_retry;
static volatile LONG64 g_lastDisplayTime, g_lastPeriod;
static SRWLOCK g_xrLock = SRWLOCK_INIT;

/* Actions */
static XrActionSet g_set = XR_NULL_HANDLE;
static XrAction a_grip, a_aim, a_trigger, a_squeeze, a_stick, a_stickClick, a_button1, a_button2, a_menu, a_haptic;
static XrPath g_handPath[2];
static XrSpace g_gripSpace[2], g_aimSpace[2];
static bool g_actionsAttached;

/* Swapchains */
struct Chain
{
    XrSwapchain handle = XR_NULL_HANDLE;
    uint32_t width = 0, height = 0, count = 0;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    ID3D12Resource* images[8] = {};
    bool released = false;      /* an image was released at least once: the layer may show it */
    bool atlas = false;         /* a place in the atlas (below), at ax, ay: its handle is the atlas's, not its own */
    int32_t ax = 0, ay = 0;
    bool pending = false;       /* ... its new picture is in the atlas's master, not yet in an image of it */
};
static XrRect2Di RectOf(const Chain& c) { return {{c.ax, c.ay}, {(int32_t)c.width, (int32_t)c.height}}; }
static Chain g_eyeChain[2], g_panel, g_laser, g_vignette, g_blind, g_ovl[OVL_COUNT], g_hudChain, g_screen, g_midChain[2];
/* The atlas: one swapchain for all the small pictures - the keypad, the codes, the pointer, the fingertip, the gun's counter, the
 * notices, the laser, the vignette, the blind - each at its own place, the quads showing their part of it. SteamVR gives a session 16
 * swapchains and no more: 0.39 had one more than 0.38 (the HUD's middle), and the stratagem codes, the pointer and the fingertip
 * found none left (a user's log: XR_ERROR_LIMIT_REACHED, the codes gone). A picture goes into the master first (a texture of the
 * atlas's size), the master whole into the next image of the swapchain. */
static Chain g_atlas;
static ID3D12Resource* g_atlasMaster;
static bool g_atlasDirty;
enum { ATLAS_W = 2048 };
static int32_t g_atlasH;
static bool g_screenNew; /* the menus' flat screen has its own picture of this frame (ScreenPicture) */
static bool g_screenSheet; /* ... and it is the game's HUD layer alone, see-through (the war table's sheet: hud.cpp HUD_WHOLE) */
static volatile LONG g_vignetteOn;
static bool g_vignetteUploaded, g_laserUploaded, g_blindUploaded;
static volatile LONG g_blindLevel; /* 0 clear .. 4 black: the eye where no eye should be (game.cpp) */
static DXGI_FORMAT g_bbFormat;
/* Each eye's last image: the pose it was made from and how far it reaches. Mono: both eyes show eye 0's. */
static XrPosef g_eyePose[2];
static Span g_eyeSpan[2];
static bool g_eyeReady[2];
static bool g_shownStereo;        /* the last frame shown went to the eyes as two pictures */
/* a menu's frame: the world around its flat screen - the second picture, for both eyes - and where that was drawn from */
static bool g_around;
static XrPosef g_aroundPose;
static Span g_aroundSpan;
/* the HUD's bands as last shown (hud.cpp): the size of the picture they are from, and its half angles */
static int g_hudW, g_hudH;
/* what lies between the bands (hud.cpp HUD_OVER): where the camera it was drawn for stood, and that camera's reach; by turns one for
 * each eye (from its own place), else the first for both */
static bool g_midOn[2];
static XrPosef g_midPose[2];
static Span g_midSpan[2];
static int g_midEyes = 1;   /* 1: the first for both eyes; 2: each eye its own */
static bool g_midOld;       /* lab "midold 1": from where the picture was drawn, as 0.39 did */
void XrMidOld(bool old) { g_midOld = old; LOG("lab: the HUD's middle from %s", old ? "the picture's place (0.39)" : "its camera's"); }
/* each eye's own view as the runtime gives it (xrLocateViews), as tangents; what the runtime is called; its projection layers show
 * the picture across that view whatever field of view they are given (Meta's, over Link: below, CropView) */
static Span g_viewSpan[2];
static volatile LONG g_viewsKnown;
static char g_runtimeName[XR_MAX_RUNTIME_NAME_SIZE];
static bool g_cropViews;
static char g_genLayer[64]; /* the frame generator among the API layers */
static uint32_t g_maxLayers = 16;
/* half the distance between the headset's eyes (xrLocateViews), metres */
static volatile LONG g_eyeHalfMicrons = 32000;
static float EyeHalf() { return (float)g_eyeHalfMicrons * 1e-6f; }
bool XrShowsStereo() { return g_shownStereo; }
float XrEyeHalf() { return EyeHalf(); }

/* D3D12 */
static ID3D12Device* g_device;
static ID3D12CommandQueue* g_queue;
/* Command recording on the game's queue: one context per thread that records - the render thread (presents) and the
 * frame thread - each with its own allocators and fence. */
struct Cmd
{
    ID3D12CommandAllocator* alloc[3] = {};
    ID3D12GraphicsCommandList* list = NULL;
    ID3D12Fence* fence = NULL;
    HANDLE event = NULL;
    UINT64 value = 0, allocFence[3] = {};
    uint32_t frame = 0;
    bool reset = false;
};
static Cmd g_cmdRender, g_cmdFrame;
static ID3D12Resource* g_upload;
static uint8_t* g_uploadMem;
/* The upload buffer's regions: each waits only for its own last copy. */
enum { UP_PANEL, UP_LASER, UP_VIGNETTE, UP_BLIND, UP_OVL0, UP_COUNT = UP_OVL0 + OVL_COUNT };
static UINT64 g_upFence[UP_COUNT];
static Cmd* g_upCmd[UP_COUNT];
static size_t g_queueOffset;

/* The arm pad and the laser, handed over from the game thread */
static const int kPanelW = kPanelPxW, kPanelH = kPanelPxH;
static const int kLaserW = 8, kLaserH = 64;
static const float kLaserLength = 12.0f;
static uint32_t g_panelPixels[kPanelW * kPanelH];
static volatile LONG g_panelDirty, g_panelVisible, g_laserVisible;
static SRWLOCK g_panelLock = SRWLOCK_INIT;

/* The stratagem keypad, hologram, stim and fingertip (strat.cpp, game.cpp): images and poses from the game thread. */
static uint32_t* g_ovlPixels[OVL_COUNT];
static volatile LONG g_ovlDirty[OVL_COUNT], g_ovlVisible[OVL_COUNT];
static XrPosef g_ovlPose[OVL_COUNT];
static float g_ovlWidth[OVL_COUNT];
/* in the upload buffer: the panel, these, the laser and the vignette, one after the other (rows of 256-byte multiples, each
 * picture from a multiple of 64 KB on) */
static constexpr size_t Room(int w, int h) { return (((size_t)(w * 4 + 255) & ~(size_t)255) * (size_t)h + 0xFFFF) & ~(size_t)0xFFFF; }
static constexpr size_t OvlOffset(int which)
{
    size_t at = Room(kPanelPxW, kPanelPxH);
    for (int i = 0; i < which; i++) at += Room(kOverlayPx[i][0], kOverlayPx[i][1]);
    return at;
}
static const size_t kLaserOffset = OvlOffset(OVL_COUNT), kVignetteOffset = kLaserOffset + Room(8, 64), kBlindOffset = kVignetteOffset + Room(128, 128),
    kUploadSize = kBlindOffset + Room(16, 4);

/* Where the overlays, the arm pad and the HUD's parts are, as the game thread set them in one step: they show with that step's
 * picture, so what lies on the arm or the gun stays on it. (Up to 0.26 they showed at once, the picture a frame or two later:
 * the pad ran ahead of a moving arm.) */
struct Placed
{
    XrPosef ovl[OVL_COUNT];
    float ovlW[OVL_COUNT];
    uint32_t ovlOn;
    XrPosef panel;
    float panelW;
    bool panelOn, panelAt;
    uint32_t hud;           /* the HUD's parts: on the visor, << 8 on the arm */
    bool laser;
    V3 laserFrom, laserDir;
};
static Placed g_placed;     /* (the frame thread) the shown picture's */
static bool g_placedOk;

/* Head poses from the game thread: each render step pushes the pose it rendered with; a present takes its own frame's. */
enum { POSE_CINEMA = 1, POSE_MARKED = 2, POSE_BOTH = 4 }; /* both: drawn for both eyes (eyes.cpp), the game's camera at the left one */
struct PoseEntry
{
    XrPosef pose;
    float fov;
    float zNear, zFar;      /* the game camera's planes (0: unknown): its depth read in metres */
    uint32_t flags;
    int8_t eye;             /* drawn for one eye alone (by turns): 0 left, 1 right; -1 not */
    bool spans;             /* the pictures' own reach (else symmetric, by fov) */
    Span span[2];
    V3 right, up, ahead, at; /* the head in the game's world */
    NearBodies bodies;
    bool hudCam;            /* the camera the HUD's markers were placed for (PushInfo) */
    XrPosef hudPose;
    float hudFov;
    int8_t hudEye;
    bool hudLop;
    Span hudSpan;
    uint32_t serial;        /* the push's number */
    XrTime base;            /* the sample's "now" (PredictBase): what the prediction is measured from */
    LONG64 wake;            /* when its game frame started (QPC; the pacing measures the frame's time to its present) */
    bool sealed;            /* XrSealFrame: what shows with it */
    Placed placed;
};
static PoseEntry g_fifo[32];
static uint32_t g_fifoHead, g_fifoTail, g_pushSerial;
static volatile LONG g_stepDone;   /* the push serial of the last render step that finished */
static SRWLOCK g_ringLock = SRWLOCK_INIT;
static uint32_t g_statDropped, g_statEmpty;

/* Cinema (menus): the last image as a flat screen at a fixed place. The arm pad's pose from the game thread. The
 * game's window. */
static XrPosef g_cinemaPose;
static float g_cinemaWidth = 2.4f;
static XrPosef g_panelPose;
static float g_panelWidthM;
static volatile LONG g_panelPoseValid;
static SRWLOCK g_poseLock = SRWLOCK_INIT;
static volatile HWND g_gameWindow;
static V3 g_laserOrigin, g_laserDir = {0, 0, -1};   /* the laser's ray from the game thread (local space) */

/* Diagnostics */
static uint32_t g_statFrames, g_statLayers, g_statPanel;
static ULONGLONG g_statSince;
static bool g_firstLayerLogged;

/* ---------------------------------------------------------------------------------------------------------------- */
/* Helpers */

static const char* XrStr(XrResult r)
{
    static char text[XR_MAX_RESULT_STRING_SIZE];
    if (p_xrResultToString && g_instance && XR_SUCCEEDED(p_xrResultToString(g_instance, r, text))) return text;
    snprintf(text, sizeof text, "XrResult %d", (int)r);
    return text;
}

/* why VR is not on, for the monitor (notice.cpp) */
static volatile LONG g_off = XR_OFF_STARTING;
static char g_offWhat[96];
static volatile LONG g_noFrames;     /* the game runs, but none of its frames reaches the mod: XR_OFF_NOFRAMES */
static char g_noFramesWho[160];
int XrOff(const char** what)
{
    if (g_noFrames && g_off == XR_OFF_STARTING) { if (what) *what = g_noFramesWho; return XR_OFF_NOFRAMES; }
    if (what) *what = g_offWhat;
    return (int)g_off;
}
static bool Off(int why, const char* what = "")
{
    snprintf(g_offWhat, sizeof g_offWhat, "%s", what);
    InterlockedExchange(&g_off, why);
    InterlockedExchange(&g_failed, 1);
    return false;
}

static bool Fail(const char* what, XrResult r, int why = XR_OFF_FAILED)
{
    char text[96];
    snprintf(text, sizeof text, "%s: %s", what, XrStr(r));
    LOG("VR off: %s failed (%s). F11 in game tries again.", what, XrStr(r));
    return Off(why, text);
}

/* The session is no use any more: all of it again, with the next present (and then the headset is waited for). */
static void Again(const char* why)
{
    LOG("%s: VR starts again", why);
    InterlockedExchange(&g_active, 0);
    InterlockedExchange(&g_off, XR_OFF_HEADSET);
    InterlockedExchange(&g_failed, 1);
    InterlockedExchange(&g_retry, 1);
}

static bool LocateIn(XrSpace space, XrTime when, XrPosef* pose, V3* velocity = NULL)
{
    if (!space || !g_local || when <= 0) return false;
    XrSpaceLocation loc = {XR_TYPE_SPACE_LOCATION};
    XrSpaceVelocity vel = {XR_TYPE_SPACE_VELOCITY};
    if (velocity) loc.next = &vel;
    if (XR_FAILED(p_xrLocateSpace(space, g_local, when, &loc)) || !(loc.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT)) return false;
    *pose = loc.pose;
    if (!(loc.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT)) pose->position = {0, 0, 0};
    if (velocity) *velocity = (vel.velocityFlags & XR_SPACE_VELOCITY_LINEAR_VALID_BIT) ? ToV(vel.linearVelocity) : V3{0, 0, 0};
    return true;
}

/* ---------------------------------------------------------------------------------------------------------------- */
/* Instance and actions */

static bool LoadLoader()
{
    if (g_xrGetProc) return true;
    if (LabActive())
    {
        /* the lab's stand-in runtime (xrfake.cpp): the same calls, no headset */
        g_xrGetProc = XrFakeGetInstanceProcAddr;
        g_xrGetProc(XR_NULL_HANDLE, "xrCreateInstance", (PFN_xrVoidFunction*)&p_xrCreateInstance);
        g_xrGetProc(XR_NULL_HANDLE, "xrEnumerateInstanceExtensionProperties", (PFN_xrVoidFunction*)&p_xrEnumerateInstanceExtensionProperties);
        LOG("lab: the stand-in OpenXR runtime answers");
        return true;
    }
    wchar_t path[MAX_PATH];
    wcscpy(path, g_modDir);
    wcscat(path, L"\\bin\\openxr_loader.dll");
    g_loader = LoadLibraryExW(path, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!g_loader) { LOG("VR off: could not load %ls (error %lu)", path, GetLastError()); return Off(XR_OFF_FAILED, "bin\\openxr_loader.dll did not load"); }
    g_xrGetProc = (PFN_xrGetInstanceProcAddr)(void*)GetProcAddress(g_loader, "xrGetInstanceProcAddr");
    if (!g_xrGetProc) { LOG("VR off: openxr_loader.dll has no xrGetInstanceProcAddr"); return Off(XR_OFF_FAILED, "openxr_loader.dll is not one"); }
    g_xrGetProc(XR_NULL_HANDLE, "xrCreateInstance", (PFN_xrVoidFunction*)&p_xrCreateInstance);
    g_xrGetProc(XR_NULL_HANDLE, "xrEnumerateInstanceExtensionProperties", (PFN_xrVoidFunction*)&p_xrEnumerateInstanceExtensionProperties);
    LOG("loaded %ls", path);
    return true;
}

#define XR_LOAD(name) g_xrGetProc(g_instance, #name, (PFN_xrVoidFunction*)&p_##name)

static XrPath Path(const char* text)
{
    XrPath path = XR_NULL_PATH;
    p_xrStringToPath(g_instance, text, &path);
    return path;
}

static bool MakeAction(XrAction* action, const char* name, const char* label, XrActionType type)
{
    XrActionCreateInfo info = {XR_TYPE_ACTION_CREATE_INFO};
    info.actionType = type;
    strcpy(info.actionName, name);
    strcpy(info.localizedActionName, label);
    info.countSubactionPaths = 2;
    info.subactionPaths = g_handPath;
    XrResult r = p_xrCreateAction(g_set, &info, action);
    if (XR_FAILED(r)) { LOG("xrCreateAction %s failed (%s)", name, XrStr(r)); return false; }
    return true;
}

static bool CreateActions()
{
    XrActionSetCreateInfo setInfo = {XR_TYPE_ACTION_SET_CREATE_INFO};
    strcpy(setInfo.actionSetName, "gameplay");
    strcpy(setInfo.localizedActionSetName, "Gameplay");
    XrResult r = p_xrCreateActionSet(g_instance, &setInfo, &g_set);
    if (XR_FAILED(r)) return Fail("xrCreateActionSet", r);
    g_handPath[0] = Path("/user/hand/left");
    g_handPath[1] = Path("/user/hand/right");
    bool ok = MakeAction(&a_grip, "grip_pose", "Grip pose", XR_ACTION_TYPE_POSE_INPUT) &&
        MakeAction(&a_aim, "aim_pose", "Aim pose", XR_ACTION_TYPE_POSE_INPUT) &&
        MakeAction(&a_trigger, "trigger", "Trigger", XR_ACTION_TYPE_FLOAT_INPUT) &&
        MakeAction(&a_squeeze, "squeeze", "Grip", XR_ACTION_TYPE_FLOAT_INPUT) &&
        MakeAction(&a_stick, "thumbstick", "Thumbstick", XR_ACTION_TYPE_VECTOR2F_INPUT) &&
        MakeAction(&a_stickClick, "thumbstick_click", "Thumbstick click", XR_ACTION_TYPE_BOOLEAN_INPUT) &&
        MakeAction(&a_button1, "button_lower", "A / X", XR_ACTION_TYPE_BOOLEAN_INPUT) &&
        MakeAction(&a_button2, "button_upper", "B / Y", XR_ACTION_TYPE_BOOLEAN_INPUT) &&
        MakeAction(&a_menu, "menu", "Menu", XR_ACTION_TYPE_BOOLEAN_INPUT) &&
        MakeAction(&a_haptic, "haptic", "Haptic", XR_ACTION_TYPE_VIBRATION_OUTPUT);
    if (!ok) return Off(XR_OFF_FAILED, "the controllers' actions");

    struct B { XrAction action; const char* path; };
    /* one controller's bindings: the runtime takes the profile of the controllers there are (SteamVR maps Touch's onto others,
     * but a Steam Frame user's buttons did nothing in 0.33: only its poses moved - so the Frame's and the Index's own too) */
    auto suggest = [](const char* name, const B* list, size_t n) -> XrResult {
        XrActionSuggestedBinding out[32];
        if (n > 32) n = 32;
        for (size_t i = 0; i < n; i++) out[i] = {list[i].action, Path(list[i].path)};
        XrInteractionProfileSuggestedBinding profile = {XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING};
        profile.interactionProfile = Path(name);
        profile.suggestedBindings = out;
        profile.countSuggestedBindings = (uint32_t)n;
        return p_xrSuggestInteractionProfileBindings(g_instance, &profile);
    };
    const B binds[] = {
        {a_grip, "/user/hand/left/input/grip/pose"}, {a_grip, "/user/hand/right/input/grip/pose"},
        {a_aim, "/user/hand/left/input/aim/pose"}, {a_aim, "/user/hand/right/input/aim/pose"},
        {a_trigger, "/user/hand/left/input/trigger/value"}, {a_trigger, "/user/hand/right/input/trigger/value"},
        {a_squeeze, "/user/hand/left/input/squeeze/value"}, {a_squeeze, "/user/hand/right/input/squeeze/value"},
        {a_stick, "/user/hand/left/input/thumbstick"}, {a_stick, "/user/hand/right/input/thumbstick"},
        {a_stickClick, "/user/hand/left/input/thumbstick/click"}, {a_stickClick, "/user/hand/right/input/thumbstick/click"},
        {a_button1, "/user/hand/left/input/x/click"}, {a_button1, "/user/hand/right/input/a/click"},
        {a_button2, "/user/hand/left/input/y/click"}, {a_button2, "/user/hand/right/input/b/click"},
        {a_menu, "/user/hand/left/input/menu/click"},
        {a_haptic, "/user/hand/left/output/haptic"}, {a_haptic, "/user/hand/right/output/haptic"},
    };
    r = suggest("/interaction_profiles/oculus/touch_controller", binds, sizeof binds / sizeof binds[0]);
    if (XR_FAILED(r)) return Fail("binding the Touch controllers", r);
    /* Valve Index: A lower, B upper on both hands; the menu is the left trackpad pressed hard */
    const B index[] = {
        {a_grip, "/user/hand/left/input/grip/pose"}, {a_grip, "/user/hand/right/input/grip/pose"},
        {a_aim, "/user/hand/left/input/aim/pose"}, {a_aim, "/user/hand/right/input/aim/pose"},
        {a_trigger, "/user/hand/left/input/trigger/value"}, {a_trigger, "/user/hand/right/input/trigger/value"},
        {a_squeeze, "/user/hand/left/input/squeeze/value"}, {a_squeeze, "/user/hand/right/input/squeeze/value"},
        {a_stick, "/user/hand/left/input/thumbstick"}, {a_stick, "/user/hand/right/input/thumbstick"},
        {a_stickClick, "/user/hand/left/input/thumbstick/click"}, {a_stickClick, "/user/hand/right/input/thumbstick/click"},
        {a_button1, "/user/hand/left/input/a/click"}, {a_button1, "/user/hand/right/input/a/click"},
        {a_button2, "/user/hand/left/input/b/click"}, {a_button2, "/user/hand/right/input/b/click"},
        {a_menu, "/user/hand/left/input/trackpad/force"},
        {a_haptic, "/user/hand/left/output/haptic"}, {a_haptic, "/user/hand/right/output/haptic"},
    };
    XrResult ri = suggest("/interaction_profiles/valve/index_controller", index, sizeof index / sizeof index[0]);
    /* Steam Frame: the left hand has a D-pad and View where Touch has X, Y and the menu; the right A, B, X, Y. As SteamVR maps
     * Touch onto it: the lower button is X / A, every upper one Y / B. */
    XrResult rf = XR_ERROR_EXTENSION_NOT_PRESENT;
    if (g_frameExt)
    {
        const B frame[] = {
            {a_grip, "/user/hand/left/input/grip/pose"}, {a_grip, "/user/hand/right/input/grip/pose"},
            {a_aim, "/user/hand/left/input/aim/pose"}, {a_aim, "/user/hand/right/input/aim/pose"},
            {a_trigger, "/user/hand/left/input/trigger/value"}, {a_trigger, "/user/hand/right/input/trigger/value"},
            {a_squeeze, "/user/hand/left/input/squeeze/value"}, {a_squeeze, "/user/hand/right/input/squeeze/value"},
            {a_stick, "/user/hand/left/input/thumbstick"}, {a_stick, "/user/hand/right/input/thumbstick"},
            {a_stickClick, "/user/hand/left/input/thumbstick/click"}, {a_stickClick, "/user/hand/right/input/thumbstick/click"},
            {a_button1, "/user/hand/left/input/dpad_down/click"}, {a_button1, "/user/hand/right/input/a/click"},
            {a_button2, "/user/hand/left/input/dpad_up/click"}, {a_button2, "/user/hand/left/input/dpad_left/click"},
            {a_button2, "/user/hand/left/input/dpad_right/click"}, {a_button2, "/user/hand/right/input/b/click"},
            {a_button2, "/user/hand/right/input/y/click"}, {a_button2, "/user/hand/right/input/x/click"},
            {a_menu, "/user/hand/left/input/view/click"},
            {a_haptic, "/user/hand/left/output/haptic"}, {a_haptic, "/user/hand/right/output/haptic"},
        };
        rf = suggest("/interaction_profiles/valve/frame_controller_valve", frame, sizeof frame / sizeof frame[0]);
    }
    LOG("actions: bindings suggested for Touch controllers, Valve Index (%s) and the Steam Frame (%s)", XR_SUCCEEDED(ri) ? "yes" : XrStr(ri),
        g_frameExt ? (XR_SUCCEEDED(rf) ? "yes" : XrStr(rf)) : "the runtime has no Frame profile");
    return true;
}

/* which controllers the runtime gave us: in the log, when they change (a Frame user's buttons did nothing: which profile then) */
static void LogInteractionProfile()
{
    if (!p_xrGetCurrentInteractionProfile || !p_xrPathToString || !g_session) return;
    for (int h = 0; h < 2; h++)
    {
        XrInteractionProfileState st = {XR_TYPE_INTERACTION_PROFILE_STATE};
        char name[XR_MAX_PATH_LENGTH] = "";
        uint32_t len = 0;
        if (XR_SUCCEEDED(p_xrGetCurrentInteractionProfile(g_session, g_handPath[h], &st)))
        {
            if (st.interactionProfile == XR_NULL_PATH) strcpy(name, "none yet");
            else p_xrPathToString(g_instance, st.interactionProfile, sizeof name, &len, name);
        }
        LOG("controllers: the %s hand as %s", h ? "right" : "left", name);
    }
}

static uint32_t g_recWidth, g_recHeight; /* the runtime's recommended eye size (0 unknown) */
uint32_t XrRecommendedWidth() { return g_recWidth; }
uint32_t XrRecommendedHeight() { return g_recHeight; }

/* With no headset there the runtime says so (Virtual Desktop: until the headset's app is connected, and its source says asking
 * again is how it is meant): a thread asks every 2 s, so VR starts by itself once it is. */
static HANDLE g_findThread;
static volatile LONG g_findStop;
static volatile LONG64 g_found; /* the system it found */
static XrResult FindHeadset(XrSystemId* id)
{
    XrSystemGetInfo sys = {XR_TYPE_SYSTEM_GET_INFO};
    sys.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
    return p_xrGetSystem(g_instance, &sys, id);
}
static DWORD WINAPI FindThread(void*)
{
    for (;;)
    {
        for (int i = 0; i < 20 && !g_findStop; i++) Sleep(100);
        if (g_findStop) return 0;
        XrSystemId id = XR_NULL_SYSTEM_ID;
        XrResult r = FindHeadset(&id);
        if (XR_SUCCEEDED(r)) { InterlockedExchange64(&g_found, (LONG64)id); return 0; }
        if (r != XR_ERROR_FORM_FACTOR_UNAVAILABLE) { Fail("xrGetSystem", r); return 0; }
    }
}
static void StopFind()
{
    InterlockedExchange64(&g_found, 0);
    if (!g_findThread) return;
    InterlockedExchange(&g_findStop, 1);
    if (WaitForSingleObject(g_findThread, 5000) != WAIT_OBJECT_0) LOG("xr: the headset's search did not stop in time");
    CloseHandle(g_findThread);
    g_findThread = NULL;
    InterlockedExchange(&g_findStop, 0);
    InterlockedExchange64(&g_found, 0);
}

/* The OpenXR layers of other programs between the mod and the runtime: modules of the process that can be one. (Two testers ran
 * frame generators; the log said nothing of them.) */
static void ListLayers()
{
    typedef BOOL(WINAPI * EnumFn)(HANDLE, HMODULE*, DWORD, LPDWORD);
    EnumFn list = (EnumFn)(void*)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "K32EnumProcessModules");
    static HMODULE mods[1024];
    DWORD got = 0;
    g_genLayer[0] = 0;
    if (!list || !list(GetCurrentProcess(), mods, sizeof mods, &got)) return;
    char all[400] = "";
    size_t k = 0;
    for (DWORD i = 0; i < got / sizeof *mods && i < 1024; i++)
    {
        if (!GetProcAddress(mods[i], "xrNegotiateLoaderApiLayerInterface")) continue;
        char path[MAX_PATH] = "", lower[MAX_PATH];
        GetModuleFileNameA(mods[i], path, MAX_PATH);
        for (size_t c = 0; c < MAX_PATH; c++) { lower[c] = (char)tolower((unsigned char)path[c]); if (!path[c]) break; }
        const char* name = strrchr(path, '\\') ? strrchr(path, '\\') + 1 : path;
        if (k + strlen(name) + 4 < sizeof all) k += (size_t)snprintf(all + k, sizeof all - k, "%s%s", k ? ", " : "", name);
        if (strstr(lower, "ofxr")) strcpy(g_genLayer, "OFXR Bridge");
        else if (strstr(lower, "vectorxr")) strcpy(g_genLayer, "VectorXR");
    }
    LOG("OpenXR: layers of other programs: %s%s%s", k ? all : "none", g_genLayer[0] ? "; frame generation: " : "", g_genLayer);
}
const char* XrFrameGenName() { return g_genLayer; }
bool XrFrameGenOn() { return g_cfg.frameGen == FRAMEGEN_ON || (g_cfg.frameGen == FRAMEGEN_AUTO && g_genLayer[0]); }

/* Meta's PC runtime (Link, Air Link) lays a projection layer's picture over the eye's own view whatever field of view the layer says
 * it has: the symmetric pictures of 0.22 to 0.38 stood some 15 degrees outwards in each eye, each its own way - double vision (testers
 * on a cable, the user too; another project measured the same: Villagers654/Venture, pull request 79). Virtual Desktop's and SteamVR
 * show a layer as it says. */
void XrLabCrop(bool on) { g_cropViews = on; LOG("lab: each eye gets the part of its picture it sees: %d", on); }
static void WhoAnswers()
{
    XrInstanceProperties p = {XR_TYPE_INSTANCE_PROPERTIES};
    g_runtimeName[0] = 0;
    if (p_xrGetInstanceProperties && XR_SUCCEEDED(p_xrGetInstanceProperties(g_instance, &p))) snprintf(g_runtimeName, sizeof g_runtimeName, "%s", p.runtimeName);
    bool meta = !_strnicmp(g_runtimeName, "Oculus", 6) || !_strnicmp(g_runtimeName, "Meta", 4);
    g_cropViews = g_cfg.cropViews == 1 || (g_cfg.cropViews == 2 && meta);
    LOG("OpenXR: the runtime is \"%s\" %u.%u.%u%s", g_runtimeName, (unsigned)XR_VERSION_MAJOR(p.runtimeVersion), (unsigned)XR_VERSION_MINOR(p.runtimeVersion),
        (unsigned)XR_VERSION_PATCH(p.runtimeVersion), g_cropViews ? ": each eye gets the part of its picture it sees (this runtime shows no other right)" : "");
    ListLayers();
}

static bool CreateInstance()
{
    uint32_t count = 0;
    XrResult r = p_xrEnumerateInstanceExtensionProperties(NULL, 0, &count, NULL);
    if (XR_FAILED(r)) return Fail("listing the runtime's extensions (is Virtual Desktop or SteamVR running?)", r, XR_OFF_RUNTIME);
    static XrExtensionProperties props[256];
    if (count > 256) count = 256;
    for (uint32_t i = 0; i < count; i++) props[i] = {XR_TYPE_EXTENSION_PROPERTIES, NULL, "", 0};
    p_xrEnumerateInstanceExtensionProperties(NULL, count, &count, props);
    bool d3d12 = false;
    for (uint32_t i = 0; i < count; i++) d3d12 |= strcmp(props[i].extensionName, XR_KHR_D3D12_ENABLE_EXTENSION_NAME) == 0;
    if (!d3d12) { LOG("VR off: the OpenXR runtime has no D3D12 support"); return Off(XR_OFF_FAILED, "the headset's software has no Direct3D 12"); }

    g_frameExt = false;
    for (uint32_t i = 0; i < count; i++) g_frameExt |= strcmp(props[i].extensionName, "XR_VALVE_frame_controller_interaction") == 0;
    const char* extensions[] = {XR_KHR_D3D12_ENABLE_EXTENSION_NAME, "XR_VALVE_frame_controller_interaction"};
    XrInstanceCreateInfo info = {XR_TYPE_INSTANCE_CREATE_INFO};
    strcpy(info.applicationInfo.applicationName, "HD2 VR");
    info.applicationInfo.applicationVersion = 12;
    strcpy(info.applicationInfo.engineName, "HellForge");
    info.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
    info.enabledExtensionCount = g_frameExt ? 2 : 1;
    info.enabledExtensionNames = extensions;
    r = p_xrCreateInstance(&info, &g_instance);
    if (XR_FAILED(r)) return Fail("xrCreateInstance", r, XR_OFF_RUNTIME);

    XR_LOAD(xrDestroyInstance); XR_LOAD(xrGetSystem); XR_LOAD(xrCreateSession); XR_LOAD(xrDestroySession);
    XR_LOAD(xrBeginSession); XR_LOAD(xrEndSession); XR_LOAD(xrPollEvent); XR_LOAD(xrCreateReferenceSpace);
    XR_LOAD(xrDestroySpace); XR_LOAD(xrLocateSpace); XR_LOAD(xrWaitFrame); XR_LOAD(xrBeginFrame); XR_LOAD(xrEndFrame);
    XR_LOAD(xrEnumerateSwapchainFormats); XR_LOAD(xrCreateSwapchain); XR_LOAD(xrDestroySwapchain);
    XR_LOAD(xrEnumerateSwapchainImages); XR_LOAD(xrAcquireSwapchainImage); XR_LOAD(xrWaitSwapchainImage);
    XR_LOAD(xrReleaseSwapchainImage); XR_LOAD(xrGetSystemProperties); XR_LOAD(xrResultToString);
    XR_LOAD(xrGetD3D12GraphicsRequirementsKHR);
    XR_LOAD(xrStringToPath); XR_LOAD(xrCreateActionSet); XR_LOAD(xrDestroyActionSet); XR_LOAD(xrCreateAction);
    XR_LOAD(xrSuggestInteractionProfileBindings); XR_LOAD(xrAttachSessionActionSets); XR_LOAD(xrSyncActions);
    XR_LOAD(xrGetActionStateFloat); XR_LOAD(xrGetActionStateBoolean); XR_LOAD(xrGetActionStateVector2f);
    XR_LOAD(xrGetActionStatePose); XR_LOAD(xrCreateActionSpace); XR_LOAD(xrApplyHapticFeedback); XR_LOAD(xrLocateViews);
    XR_LOAD(xrEnumerateViewConfigurationViews); XR_LOAD(xrGetCurrentInteractionProfile); XR_LOAD(xrPathToString);
    XR_LOAD(xrGetInstanceProperties);
    WhoAnswers();
    if (!CreateActions()) return false;

    XrSystemId id = XR_NULL_SYSTEM_ID;
    r = FindHeadset(&id);
    if (XR_SUCCEEDED(r)) InterlockedExchange64(&g_found, (LONG64)id);
    else if (r != XR_ERROR_FORM_FACTOR_UNAVAILABLE) return Fail("xrGetSystem", r);
    else
    {
        LOG("VR waits: the runtime sees no headset (%s). It starts by itself once one is connected%s", XrStr(r),
            InputSandboxed() ? " - but HellForge's Sandbox is on, and Windows keeps a sandboxed game away from the headset's software: turn it off in HellForge's Settings" : "");
        InterlockedExchange(&g_off, XR_OFF_HEADSET);
        g_findThread = CreateThread(NULL, 0, FindThread, NULL, 0, NULL);
        if (!g_findThread) return Fail("xrGetSystem", r, XR_OFF_HEADSET);
    }
    return true;
}

/* the headset is there: what it is */
static bool SystemFound()
{
    g_system = (XrSystemId)InterlockedCompareExchange64(&g_found, 0, 0);
    if (!g_system) return false;
    StopFind();
    XrSystemProperties sp = {XR_TYPE_SYSTEM_PROPERTIES};
    p_xrGetSystemProperties(g_instance, g_system, &sp);
    if (sp.graphicsProperties.maxLayerCount >= 16) g_maxLayers = sp.graphicsProperties.maxLayerCount;
    LOG("OpenXR: system \"%s\", %u layers", sp.systemName, sp.graphicsProperties.maxLayerCount);
    /* the runtime's own eye resolution (Virtual Desktop: its "VR graphics quality"): the native render size */
    XrViewConfigurationView views[2] = {{XR_TYPE_VIEW_CONFIGURATION_VIEW}, {XR_TYPE_VIEW_CONFIGURATION_VIEW}};
    uint32_t nv = 0;
    if (p_xrEnumerateViewConfigurationViews &&
        XR_SUCCEEDED(p_xrEnumerateViewConfigurationViews(g_instance, g_system, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 2, &nv, views)) && nv >= 1)
    {
        g_recWidth = views[0].recommendedImageRectWidth;
        g_recHeight = views[0].recommendedImageRectHeight;
        LOG("OpenXR: the runtime renders each eye at %ux%u (at most %ux%u)", views[0].recommendedImageRectWidth,
            views[0].recommendedImageRectHeight, views[0].maxImageRectWidth, views[0].maxImageRectHeight);
    }
    return true;
}

/* ---------------------------------------------------------------------------------------------------------------- */
/* Session */

static void DestroyChain(Chain& c)
{
    if (c.handle && !c.atlas) p_xrDestroySwapchain(c.handle);
    c = Chain();
}

static void WaitCmd(Cmd& c, UINT64 value)
{
    if (c.fence && c.event && value && c.fence->GetCompletedValue() < value)
    {
        c.fence->SetEventOnCompletion(value, c.event);
        WaitForSingleObject(c.event, 1000);
    }
}

static bool MakeCmd(Cmd& c)
{
    for (auto& a : c.alloc)
        if (FAILED(g_device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, __uuidof(ID3D12CommandAllocator), (void**)&a))) return false;
    if (FAILED(g_device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, c.alloc[0], NULL, __uuidof(ID3D12GraphicsCommandList), (void**)&c.list)) ||
        FAILED(c.list->Close()) || FAILED(g_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, __uuidof(ID3D12Fence), (void**)&c.fence)))
        return false;
    c.event = CreateEventW(NULL, FALSE, FALSE, NULL);
    return c.event != NULL;
}

static void FreeCmd(Cmd& c)
{
    WaitCmd(c, c.value);
    if (c.list) c.list->Release();
    for (auto& a : c.alloc) if (a) a->Release();
    if (c.fence) c.fence->Release();
    if (c.event) CloseHandle(c.event);
    c = Cmd();
}

static void FreeCaptures();
static void ReleaseD3D()
{
    WaitCmd(g_cmdRender, g_cmdRender.value);
    WaitCmd(g_cmdFrame, g_cmdFrame.value);
    if (g_queue) StereoRelease(g_queue);
    FreeCaptures();
    if (g_upload) g_upload->Release();
    FreeCmd(g_cmdRender);
    FreeCmd(g_cmdFrame);
    for (auto& c : g_upCmd) c = NULL;
    for (auto& v : g_upFence) v = 0;
    if (g_queue) g_queue->Release();
    if (g_device) g_device->Release();
    g_upload = NULL; g_uploadMem = NULL; g_queue = NULL; g_device = NULL;
}

static void DestroySession()
{
    InterlockedExchange(&g_active, 0);
    AcquireSRWLockExclusive(&g_xrLock);
    DestroyChain(g_midChain[0]);
    DestroyChain(g_midChain[1]);
    g_midOn[0] = g_midOn[1] = false;
    DestroyChain(g_eyeChain[0]); DestroyChain(g_eyeChain[1]); DestroyChain(g_panel); DestroyChain(g_laser); DestroyChain(g_vignette); DestroyChain(g_blind); DestroyChain(g_hudChain); DestroyChain(g_screen);
    for (auto& o : g_ovl) DestroyChain(o);
    DestroyChain(g_atlas);
    if (g_atlasMaster) { g_atlasMaster->Release(); g_atlasMaster = NULL; }
    g_atlasDirty = false;
    g_eyeReady[0] = g_eyeReady[1] = g_around = false;
    g_laserUploaded = g_vignetteUploaded = g_blindUploaded = false;
    for (int h = 0; h < 2; h++)
    {
        if (g_gripSpace[h]) p_xrDestroySpace(g_gripSpace[h]);
        if (g_aimSpace[h]) p_xrDestroySpace(g_aimSpace[h]);
        g_gripSpace[h] = g_aimSpace[h] = XR_NULL_HANDLE;
    }
    if (g_local) p_xrDestroySpace(g_local);
    if (g_view) p_xrDestroySpace(g_view);
    if (g_floor) p_xrDestroySpace(g_floor);
    g_floor = XR_NULL_HANDLE;
    if (g_session) p_xrDestroySession(g_session);
    g_local = g_view = XR_NULL_HANDLE;
    g_session = XR_NULL_HANDLE;
    g_running = false;
    g_actionsAttached = false;
    g_state = XR_SESSION_STATE_UNKNOWN;
    ReleaseD3D(); /* inside the lock: the render thread's captures take it shared */
    ReleaseSRWLockExclusive(&g_xrLock);
}

static void DestroyAll()
{
    StopFind();
    DestroySession();
    if (g_set) p_xrDestroyActionSet(g_set);
    g_set = XR_NULL_HANDLE;
    if (g_instance) p_xrDestroyInstance(g_instance);
    g_instance = XR_NULL_HANDLE;
    g_system = XR_NULL_SYSTEM_ID;
}

static ID3D12CommandQueue* QueueOf(IDXGISwapChain3* chain)
{
    if (g_queueOffset == 0) return NULL;
    ID3D12CommandQueue* queue = NULL;
    if (g_hf->read((uintptr_t)chain + g_queueOffset, &queue, sizeof queue)) return NULL;
    return queue;
}

static bool CreateSession(IDXGISwapChain3* chain)
{
    ID3D12Device* device = NULL;
    if (FAILED(chain->GetDevice(__uuidof(ID3D12Device), (void**)&device)))
    { LOG("VR off: the swap chain is not a D3D12 one"); return Off(XR_OFF_FAILED, "the game does not run on Direct3D 12"); }
    ID3D12CommandQueue* queue = QueueOf(chain);
    if (!queue) { device->Release(); LOG("VR off: the swap chain's queue was not found"); return Off(XR_OFF_FAILED, "the game's drawing queue was not found"); }
    queue->AddRef();
    g_device = device;
    g_queue = queue;

    XrGraphicsRequirementsD3D12KHR req = {XR_TYPE_GRAPHICS_REQUIREMENTS_D3D12_KHR};
    XrResult r = p_xrGetD3D12GraphicsRequirementsKHR(g_instance, g_system, &req);
    if (XR_FAILED(r)) return Fail("xrGetD3D12GraphicsRequirementsKHR", r);
    LUID luid = g_device->GetAdapterLuid();
    bool otherGpu = !LabActive() && memcmp(&luid, &req.adapterLuid, sizeof luid) != 0;
    if (otherGpu)
        LOG("warning: the game renders on another GPU than the headset runtime wants (Windows graphics settings: helldivers2.exe High performance)");

    XrGraphicsBindingD3D12KHR binding = {XR_TYPE_GRAPHICS_BINDING_D3D12_KHR};
    binding.device = g_device;
    binding.queue = g_queue;
    XrSessionCreateInfo info = {XR_TYPE_SESSION_CREATE_INFO};
    info.next = &binding;
    info.systemId = g_system;
    XrSession session = XR_NULL_HANDLE;
    r = p_xrCreateSession(g_instance, &info, &session);
    if (XR_FAILED(r)) return Fail("xrCreateSession", r, otherGpu ? XR_OFF_GPU : XR_OFF_FAILED);

    XrReferenceSpaceCreateInfo space = {XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
    space.poseInReferenceSpace.orientation.w = 1;
    space.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
    XrSpace local = XR_NULL_HANDLE, view = XR_NULL_HANDLE;
    if (XR_FAILED(r = p_xrCreateReferenceSpace(session, &space, &local))) { p_xrDestroySession(session); return Fail("creating the local space", r); }
    space.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
    if (XR_FAILED(r = p_xrCreateReferenceSpace(session, &space, &view))) { p_xrDestroySpace(local); p_xrDestroySession(session); return Fail("creating the view space", r); }

    XrSessionActionSetsAttachInfo attach = {XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO};
    attach.countActionSets = 1;
    attach.actionSets = &g_set;
    if (XR_FAILED(r = p_xrAttachSessionActionSets(session, &attach))) LOG("attaching the controller actions failed (%s); no controllers", XrStr(r));
    else g_actionsAttached = true;
    XrSpace grip[2] = {}, aim[2] = {};
    for (int h = 0; h < 2 && g_actionsAttached; h++)
    {
        XrActionSpaceCreateInfo as = {XR_TYPE_ACTION_SPACE_CREATE_INFO};
        as.poseInActionSpace.orientation.w = 1;
        as.subactionPath = g_handPath[h];
        as.action = a_grip;
        p_xrCreateActionSpace(session, &as, &grip[h]);
        as.action = a_aim;
        p_xrCreateActionSpace(session, &as, &aim[h]);
    }

    if (!MakeCmd(g_cmdRender) || !MakeCmd(g_cmdFrame)) { LOG("VR off: could not create the copy command lists"); return Off(XR_OFF_FAILED, "the graphics driver made no command lists"); }
    StereoInit(g_device, g_queue);

    /* One upload buffer for the quads' images (rows padded to 256 bytes). */
    D3D12_HEAP_PROPERTIES heap = {D3D12_HEAP_TYPE_UPLOAD, D3D12_CPU_PAGE_PROPERTY_UNKNOWN, D3D12_MEMORY_POOL_UNKNOWN, 0, 0};
    D3D12_RESOURCE_DESC buf = {};
    buf.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    buf.Width = kUploadSize;
    buf.Height = 1; buf.DepthOrArraySize = 1; buf.MipLevels = 1; buf.SampleDesc.Count = 1;
    buf.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if (FAILED(g_device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buf, D3D12_RESOURCE_STATE_GENERIC_READ, NULL, __uuidof(ID3D12Resource), (void**)&g_upload)) ||
        FAILED(g_upload->Map(0, NULL, (void**)&g_uploadMem)))
    { LOG("the upload buffer could not be made; no arm pad or keypad"); if (g_upload) g_upload->Release(); g_upload = NULL; g_uploadMem = NULL; }

    AcquireSRWLockExclusive(&g_xrLock);
    g_session = session;
    g_local = local;
    space.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_STAGE;
    if (XR_FAILED(p_xrCreateReferenceSpace(session, &space, &g_floor))) { g_floor = XR_NULL_HANDLE; LOG("OpenXR: the headset's software knows no floor: HEIGHT cannot be automatic"); }
    g_view = view;
    for (int h = 0; h < 2; h++) { g_gripSpace[h] = grip[h]; g_aimSpace[h] = aim[h]; }
    ReleaseSRWLockExclusive(&g_xrLock);
    LOG("OpenXR session on the game's D3D12 device and queue %p; controllers %s", (void*)g_queue, g_actionsAttached ? "on" : "off");
    return true;
}

/* ---------------------------------------------------------------------------------------------------------------- */
/* Swapchains */

static DXGI_FORMAT PickFormat(const DXGI_FORMAT* wants, int count)
{
    int64_t formats[64];
    uint32_t n = 0;
    p_xrEnumerateSwapchainFormats(g_session, 64, &n, formats);
    for (int w = 0; w < count; w++)
        for (uint32_t i = 0; i < n; i++)
            if (formats[i] == (int64_t)wants[w]) return wants[w];
    return DXGI_FORMAT_UNKNOWN;
}

static bool MakeChain(Chain& c, uint32_t width, uint32_t height, DXGI_FORMAT format, const char* what, uint32_t mips = 1)
{
    XrSwapchainCreateInfo info = {XR_TYPE_SWAPCHAIN_CREATE_INFO};
    info.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT;
    info.format = format;
    info.sampleCount = 1;
    info.width = width;
    info.height = height;
    info.faceCount = 1;
    info.arraySize = 1;
    info.mipCount = mips;
    XrResult r = p_xrCreateSwapchain(g_session, &info, &c.handle);
    if (XR_FAILED(r)) { static int n; if (n++ < 20) LOG("xrCreateSwapchain (%s) failed (%s)", what, XrStr(r)); c.handle = XR_NULL_HANDLE; return false; }
    XrSwapchainImageD3D12KHR images[8];
    for (auto& i : images) i = {XR_TYPE_SWAPCHAIN_IMAGE_D3D12_KHR};
    uint32_t count = 0;
    p_xrEnumerateSwapchainImages(c.handle, 8, &count, (XrSwapchainImageBaseHeader*)images);
    for (uint32_t i = 0; i < count; i++) c.images[i] = images[i].texture;
    c.count = count;
    c.width = width;
    c.height = height;
    c.format = format;
    LOG("swapchain %s %ux%u, DXGI format %d, %u images", what, width, height, (int)format, count);
    return true;
}

static bool IsHdr(DXGI_FORMAT f) { return f == DXGI_FORMAT_R10G10B10A2_UNORM || f == DXGI_FORMAT_R16G16B16A16_FLOAT; }
static bool EnsureEyeChain(int eye, uint32_t width, uint32_t height, DXGI_FORMAT bb)
{
    /* only this eye's chain is remade when its size changes; a new back buffer format remakes both */
    Chain& c = g_eyeChain[eye];
    if (c.handle && width == c.width && height == c.height && bb == g_bbFormat) return true;
    if (bb != g_bbFormat)
    {
        DestroyChain(g_eyeChain[0]);
        DestroyChain(g_eyeChain[1]);
        g_eyeReady[0] = g_eyeReady[1] = false;
    }
    else if (c.handle)
    {
        DestroyChain(c);
        g_eyeReady[eye] = false;
    }
    DXGI_FORMAT wants[2] = {bb, bb};
    if (bb == DXGI_FORMAT_R8G8B8A8_UNORM) wants[0] = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    if (bb == DXGI_FORMAT_B8G8R8A8_UNORM) wants[0] = DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
    /* an HDR picture (a monitor with HDR on): not one for a headset. The game's HDR is switched off (graphics.cpp); until it is, the
     * picture is turned into a plain one on its way (a tester on 0.37: VR off, "no picture format both the game and the headset know") */
    if (IsHdr(bb))
    {
        wants[0] = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
        wants[1] = DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
        static bool told;
        if (!told) { told = true; LOG("xr: the game draws in HDR (DXGI %d): turned into a plain picture for the headset until its HDR is off", (int)bb); }
    }
    DXGI_FORMAT format = PickFormat(wants, 2);
    if (format == DXGI_FORMAT_UNKNOWN)
    { LOG("VR off: no swapchain format the back buffer (DXGI %d) copies into", (int)bb); return Off(XR_OFF_FAILED, "no picture format both the game and the headset know"); }
    g_bbFormat = bb;
    return MakeChain(c, width, height, format, eye == 0 ? "left eye / mono" : "right eye");
}

/* the atlas's places: the overlays (but the VR page, too big), then the laser, the vignette and the blind - in rows, the tallest first,
 * 2 pixels apart (a quad's edge samples no neighbour) */
enum { SLOT_LASER = OVL_COUNT, SLOT_VIGNETTE, SLOT_BLIND, SLOTS };
static int32_t g_slotX[SLOTS], g_slotY[SLOTS];
static bool InAtlas(int slot) { return slot != OVL_OPTIONS; }
static void SlotSize(int s, int* w, int* h)
{
    if (s < OVL_COUNT) { *w = kOverlayPx[s][0]; *h = kOverlayPx[s][1]; }
    else if (s == SLOT_LASER) { *w = kLaserW; *h = kLaserH; }
    else if (s == SLOT_VIGNETTE) { *w = 128; *h = 128; }
    else { *w = 16; *h = 4; }
}
static void PackAtlas()
{
    int order[SLOTS], n = 0;
    for (int s = 0; s < SLOTS; s++) if (InAtlas(s)) order[n++] = s;
    for (int i = 1; i < n; i++)
        for (int j = i; j > 0; j--)
        {
            int wa, ha, wb, hb;
            SlotSize(order[j - 1], &wa, &ha);
            SlotSize(order[j], &wb, &hb);
            if (hb <= ha) break;
            int t = order[j]; order[j] = order[j - 1]; order[j - 1] = t;
        }
    int32_t x = 0, y = 0, row = 0;
    for (int i = 0; i < n; i++)
    {
        int w, h;
        SlotSize(order[i], &w, &h);
        if (x + w > ATLAS_W) { y += row + 2; x = 0; row = 0; }
        g_slotX[order[i]] = x; g_slotY[order[i]] = y;
        x += w + 2;
        if (h > row) row = h;
    }
    g_atlasH = (y + row + 3) & ~3;
}
static bool EnsureAtlas(const DXGI_FORMAT* wants)
{
    if (g_atlas.handle) return true;
    static int tries;
    if (tries >= 3) return false;
    tries++;
    PackAtlas();
    DXGI_FORMAT f = PickFormat(wants, 2);
    if (f == DXGI_FORMAT_UNKNOWN || !MakeChain(g_atlas, ATLAS_W, (uint32_t)g_atlasH, f, "atlas of the small pictures")) return false;
    D3D12_HEAP_PROPERTIES heap = {D3D12_HEAP_TYPE_DEFAULT, D3D12_CPU_PAGE_PROPERTY_UNKNOWN, D3D12_MEMORY_POOL_UNKNOWN, 0, 0};
    D3D12_RESOURCE_DESC d = {};
    d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    d.Width = ATLAS_W; d.Height = (UINT)g_atlasH; d.DepthOrArraySize = 1; d.MipLevels = 1; d.Format = f; d.SampleDesc.Count = 1;
    if (FAILED(g_device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_COPY_SOURCE, NULL, __uuidof(ID3D12Resource), (void**)&g_atlasMaster)))
    { LOG("xr: the atlas's master could not be made"); g_atlasMaster = NULL; DestroyChain(g_atlas); return false; }
    tries = 0;
    return true;
}
static void Member(Chain& c, int slot)
{
    if (c.handle) return;
    int w, h;
    SlotSize(slot, &w, &h);
    c = Chain();
    c.atlas = true;
    c.handle = g_atlas.handle;
    c.width = (uint32_t)w; c.height = (uint32_t)h;
    c.ax = g_slotX[slot]; c.ay = g_slotY[slot];
    c.format = g_atlas.format;
}

static void EnsureOverlayChains()
{
    if (!g_uploadMem) return;
    const DXGI_FORMAT wants[2] = {DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, DXGI_FORMAT_R8G8B8A8_UNORM};
    bool atlas = EnsureAtlas(wants);
    if (!g_panel.handle && g_cfg.panel)
    {
        DXGI_FORMAT f = PickFormat(wants, 2);
        if (f != DXGI_FORMAT_UNKNOWN) MakeChain(g_panel, kPanelW, kPanelH, f, "arm pad");
    }
    if (atlas)
    {
        if (!g_laser.handle && (g_cfg.laser == LASER_RED || !g_cfg.vehicleSeat)) Member(g_laser, SLOT_LASER);
        if (!g_vignette.handle && g_cfg.vignette) Member(g_vignette, SLOT_VIGNETTE);
        if (!g_blind.handle) Member(g_blind, SLOT_BLIND);
    }
    static const char* names[OVL_COUNT] = {"gun's counter", "stratagem keypad", "stratagem hologram", "stim", "fingertip", "pointer", "interaction card",
        "menu screen's edge", "VR settings tab", "VR settings", "VR settings pointer", "notice", "gun switches"};
    for (int i = 0; i < OVL_COUNT; i++)
        if (!g_ovl[i].handle && g_ovlVisible[i])
        {
            if (InAtlas(i)) { if (atlas) Member(g_ovl[i], i); }
            else
            {
                DXGI_FORMAT f = PickFormat(wants, 2);
                if (f != DXGI_FORMAT_UNKNOWN) MakeChain(g_ovl[i], kOverlayPx[i][0], kOverlayPx[i][1], f, names[i]);
            }
            InterlockedExchange(&g_ovlDirty[i], 1);
        }
}

/* ---------------------------------------------------------------------------------------------------------------- */
/* Command recording on the game's queue */

static void NextFrame(Cmd& c) { c.frame++; c.reset = false; }

static bool BeginList(Cmd& c)
{
    uint32_t slot = c.frame % 3;
    if (!c.reset)
    {
        WaitCmd(c, c.allocFence[slot]);
        if (FAILED(c.alloc[slot]->Reset())) return false;
        c.reset = true;
    }
    return SUCCEEDED(c.list->Reset(c.alloc[slot], NULL));
}

static bool SubmitList(Cmd& c)
{
    if (FAILED(c.list->Close())) return false;
    ID3D12CommandList* lists[] = {c.list};
    g_queue->ExecuteCommandLists(1, lists);
    g_queue->Signal(c.fence, ++c.value);
    c.allocFence[c.frame % 3] = c.value;
    return true;
}

/* A whole texture copied into another; each is in its resting state before and after (no barrier when that is the
 * copy's own state already). */
static bool CopyInto(Cmd& cmd, ID3D12Resource* src, D3D12_RESOURCE_STATES srcState, ID3D12Resource* dst, D3D12_RESOURCE_STATES dstState)
{
    if (!BeginList(cmd)) return false;
    D3D12_RESOURCE_BARRIER before[2], after[2];
    int n = 0;
    if (srcState != D3D12_RESOURCE_STATE_COPY_SOURCE)
    {
        Barrier(src, srcState, D3D12_RESOURCE_STATE_COPY_SOURCE, &before[n]);
        Barrier(src, D3D12_RESOURCE_STATE_COPY_SOURCE, srcState, &after[n]);
        n++;
    }
    if (dstState != D3D12_RESOURCE_STATE_COPY_DEST)
    {
        Barrier(dst, dstState, D3D12_RESOURCE_STATE_COPY_DEST, &before[n]);
        Barrier(dst, D3D12_RESOURCE_STATE_COPY_DEST, dstState, &after[n]);
        n++;
    }
    if (n) cmd.list->ResourceBarrier((UINT)n, before);
    D3D12_TEXTURE_COPY_LOCATION d = {}, sl = {};
    d.pResource = dst;
    d.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    sl.pResource = src;
    sl.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    cmd.list->CopyTextureRegion(&d, 0, 0, 0, &sl, NULL);
    if (n) cmd.list->ResourceBarrier((UINT)n, after);
    return SubmitList(cmd);
}

/* Uploads RGBA pixels (straight alpha, as drawn) into the next image of a swapchain, through the upload buffer at
 * offset (its region). The runtime blends a quad's colours as premultiplied by alpha, so they are multiplied here: 0.11
 * uploaded them as drawn, and a faint hologram (alpha 125) still showed its letters at full brightness. */
static bool UploadImage(Cmd& cmd, Chain& c, const uint32_t* pixels, size_t offset, int region)
{
    if (!c.handle || !g_uploadMem) return false;
    if (g_upCmd[region]) WaitCmd(*g_upCmd[region], g_upFence[region]);
    const UINT pitch = (c.width * 4 + 255) & ~255u;
    for (uint32_t y = 0; y < c.height; y++)
    {
        const uint32_t* s = pixels + (size_t)y * c.width;
        uint32_t* d = (uint32_t*)(g_uploadMem + offset + (size_t)y * pitch);
        for (uint32_t x = 0; x < c.width; x++)
        {
            uint32_t p = s[x], a = p >> 24;
            if (a == 255) { d[x] = p; continue; }
            uint32_t r = (p & 0xFF) * a / 255, g = ((p >> 8) & 0xFF) * a / 255, b = ((p >> 16) & 0xFF) * a / 255;
            d[x] = (a << 24) | (b << 16) | (g << 8) | r;
        }
    }

    if (c.atlas)
    {
        if (!g_atlasMaster || !BeginList(cmd)) return false;
        D3D12_RESOURCE_BARRIER b[2];
        Barrier(g_atlasMaster, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COPY_DEST, &b[0]);
        Barrier(g_atlasMaster, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE, &b[1]);
        cmd.list->ResourceBarrier(1, &b[0]);
        D3D12_TEXTURE_COPY_LOCATION dst = {}, src = {};
        dst.pResource = g_atlasMaster;
        dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        src.pResource = g_upload;
        src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        src.PlacedFootprint.Offset = offset;
        src.PlacedFootprint.Footprint = {c.format, c.width, c.height, 1, pitch};
        cmd.list->CopyTextureRegion(&dst, (UINT)c.ax, (UINT)c.ay, 0, &src, NULL);
        cmd.list->ResourceBarrier(1, &b[1]);
        if (!SubmitList(cmd)) return false;
        g_upFence[region] = cmd.value; g_upCmd[region] = &cmd;
        c.pending = true;
        g_atlasDirty = true;
        return true;
    }
    uint32_t index = 0;
    XrSwapchainImageAcquireInfo acquire = {XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
    XrSwapchainImageWaitInfo wait = {XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
    wait.timeout = 100000000;
    XrSwapchainImageReleaseInfo release = {XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
    if (XR_FAILED(p_xrAcquireSwapchainImage(c.handle, &acquire, &index)) || XR_FAILED(p_xrWaitSwapchainImage(c.handle, &wait))) return false;
    bool ok = false;
    if (index < c.count && BeginList(cmd))
    {
        ID3D12Resource* image = c.images[index];
        D3D12_RESOURCE_BARRIER b[2];
        Barrier(image, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_DEST, &b[0]);
        Barrier(image, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_RENDER_TARGET, &b[1]);
        cmd.list->ResourceBarrier(1, &b[0]);
        D3D12_TEXTURE_COPY_LOCATION dst = {}, src = {};
        dst.pResource = image;
        dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        src.pResource = g_upload;
        src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        src.PlacedFootprint.Offset = offset;
        src.PlacedFootprint.Footprint = {c.format, c.width, c.height, 1, pitch};
        cmd.list->CopyTextureRegion(&dst, 0, 0, 0, &src, NULL);
        cmd.list->ResourceBarrier(1, &b[1]);
        ok = SubmitList(cmd);
        if (ok) { g_upFence[region] = cmd.value; g_upCmd[region] = &cmd; }
    }
    p_xrReleaseSwapchainImage(c.handle, &release);
    if (ok) c.released = true;
    return ok;
}

static void FlushAtlas(Cmd& cmd)
{
    if (!g_atlasDirty || !g_atlas.handle || !g_atlasMaster) return;
    uint32_t index = 0;
    XrSwapchainImageAcquireInfo acquire = {XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
    XrSwapchainImageWaitInfo wait = {XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
    wait.timeout = 100000000;
    XrSwapchainImageReleaseInfo release = {XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
    if (XR_FAILED(p_xrAcquireSwapchainImage(g_atlas.handle, &acquire, &index)) || XR_FAILED(p_xrWaitSwapchainImage(g_atlas.handle, &wait))) return;
    bool ok = index < g_atlas.count && CopyInto(cmd, g_atlasMaster, D3D12_RESOURCE_STATE_COPY_SOURCE, g_atlas.images[index], D3D12_RESOURCE_STATE_RENDER_TARGET);
    p_xrReleaseSwapchainImage(g_atlas.handle, &release);
    if (!ok) return;
    g_atlas.released = true;
    g_atlasDirty = false;
    Chain* members[] = {&g_laser, &g_vignette, &g_blind};
    for (Chain* m : members) if (m->pending) { m->pending = false; m->released = true; }
    for (auto& o : g_ovl) if (o.pending) { o.pending = false; o.released = true; }
}

static void UploadOverlays(Cmd& cmd)
{
    if (g_laser.handle && !g_laserUploaded)
    {
        static uint32_t laser[kLaserW * kLaserH];
        for (int y = 0; y < kLaserH; y++)
            for (int x = 0; x < kLaserW; x++)
            {
                float across = 1.0f - fabsf((x + 0.5f) / kLaserW * 2 - 1);   /* 1 in the middle */
                float closeness = (y + 0.5f) / kLaserH;                      /* row 0 is the quad's top: the far end */
                uint32_t a = (uint32_t)(255 * across * across * (0.15f + 0.85f * closeness));
                laser[y * kLaserW + x] = (a << 24) | (40u << 16) | (60u << 8) | 255u; /* ABGR: red */
            }
        g_laserUploaded = UploadImage(cmd, g_laser, laser, kLaserOffset, UP_LASER);
    }
    if (g_vignette.handle && !g_vignetteUploaded)
    {
        /* black, clear in the middle; opaque from 85% of the radius out */
        static uint32_t v[128 * 128];
        for (int y = 0; y < 128; y++)
            for (int x = 0; x < 128; x++)
            {
                float dx = (x + 0.5f) / 64 - 1, dy = (y + 0.5f) / 64 - 1, r = sqrtf(dx * dx + dy * dy);
                float t = Clampf((r - 0.45f) / 0.4f, 0, 1);
                uint32_t a = (uint32_t)(255 * t * t * (3 - 2 * t));
                v[y * 128 + x] = a << 24;
            }
        g_vignetteUploaded = UploadImage(cmd, g_vignette, v, kVignetteOffset, UP_VIGNETTE);
    }
    if (g_blind.handle && !g_blindUploaded)
    {
        /* four cells, 4 x 4 each: black at a quarter, a half, three quarters, all */
        static uint32_t v[16 * 4];
        for (int y = 0; y < 4; y++)
            for (int x = 0; x < 16; x++) v[y * 16 + x] = (uint32_t)(64 * (x / 4 + 1) - (x / 4 == 3)) << 24;
        g_blindUploaded = UploadImage(cmd, g_blind, v, kBlindOffset, UP_BLIND);
    }
    if (g_panel.handle && InterlockedExchange(&g_panelDirty, 0))
    {
        static uint32_t copy[kPanelW * kPanelH];
        AcquireSRWLockShared(&g_panelLock);
        memcpy(copy, g_panelPixels, sizeof copy);
        ReleaseSRWLockShared(&g_panelLock);
        UploadImage(cmd, g_panel, copy, 0, UP_PANEL);
    }
    for (int i = 0; i < OVL_COUNT; i++)
        if (g_ovl[i].handle && g_ovlPixels[i] && InterlockedExchange(&g_ovlDirty[i], 0))
        {
            static uint32_t copy[kOverlayPx[OVL_OPTIONS][0] * kOverlayPx[OVL_OPTIONS][1]]; /* (the biggest) */
            size_t n = (size_t)kOverlayPx[i][0] * kOverlayPx[i][1];
            if (n > sizeof copy / 4) continue;
            AcquireSRWLockShared(&g_panelLock);
            memcpy(copy, g_ovlPixels[i], n * 4);
            ReleaseSRWLockShared(&g_panelLock);
            UploadImage(cmd, g_ovl[i], copy, OvlOffset(i), UP_OVL0 + i);
        }
    FlushAtlas(cmd);
}

/* ---------------------------------------------------------------------------------------------------------------- */
/* Layers */

static XrPosef ToPose(Q q, V3 p) { return {{q.x, q.y, q.z, q.w}, {p.x, p.y, p.z}}; }

static void PlacedNow(Placed* p)
{
    AcquireSRWLockShared(&g_poseLock);
    memcpy(p->ovl, g_ovlPose, sizeof p->ovl);
    memcpy(p->ovlW, g_ovlWidth, sizeof p->ovlW);
    p->panel = g_panelPose;
    p->panelW = g_panelWidthM;
    p->laserFrom = g_laserOrigin;
    p->laserDir = g_laserDir;
    ReleaseSRWLockShared(&g_poseLock);
    p->ovlOn = 0;
    for (int i = 0; i < OVL_COUNT; i++) if (g_ovlVisible[i]) p->ovlOn |= 1u << i;
    p->panelOn = g_panelVisible != 0;
    p->panelAt = g_panelPoseValid != 0;
    p->laser = g_laserVisible != 0;
    p->hud = 0;
}

static bool OverlayLayer(int i, const Placed& placed, XrCompositionLayerQuad* quad)
{
    if (!(placed.ovlOn >> i & 1) || !g_ovl[i].handle || !g_ovl[i].released) return false;
    *quad = {XR_TYPE_COMPOSITION_LAYER_QUAD};
    quad->layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
    quad->space = g_local;
    quad->eyeVisibility = XR_EYE_VISIBILITY_BOTH;
    quad->subImage.swapchain = g_ovl[i].handle;
    quad->subImage.imageRect = RectOf(g_ovl[i]);
    quad->pose = placed.ovl[i];
    float w = placed.ovlW[i];
    quad->size = {w, w * (float)g_ovl[i].height / (float)g_ovl[i].width};
    return true;
}

/* The laser: a thin quad along the line the shots take, with the gun as drawn, turned about the line to face the eye. */
static bool LaserLayer(const Placed& placed, const XrPosef& head, XrCompositionLayerQuad* quad)
{
    if (!placed.laser || !g_laser.released) return false;
    V3 d = placed.laserDir, start = placed.laserFrom;
    V3 centre = start + d * (kLaserLength * 0.5f);
    V3 toEye = ToV(head.position) - centre;
    V3 n = Norm(toEye - d * Dot(toEye, d), {0, 1, 0});
    V3 x = Norm(Cross(d, n));
    *quad = {XR_TYPE_COMPOSITION_LAYER_QUAD};
    quad->layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
    quad->space = g_local;
    quad->eyeVisibility = XR_EYE_VISIBILITY_BOTH;
    quad->subImage.swapchain = g_laser.handle;
    quad->subImage.imageRect = RectOf(g_laser);
    quad->pose = ToPose(QFromAxes(x, d, n), centre);
    quad->size = {0.005f, kLaserLength};
    return true;
}

/* The arm pad: where the game thread put it (over the left forearm, or in front of you), else on the left controller. */
static bool PanelLayer(XrTime when, const Placed& placed, XrCompositionLayerQuad* quad)
{
    if (!placed.panelOn || !g_panel.released) return false;
    XrPosef pose;
    float width = g_cfg.panelWidth;
    if (placed.panelAt)
    {
        pose = placed.panel;
        if (placed.panelW > 0) width = placed.panelW;
    }
    else
    {
        /* no forearm from the body: the left controller's own frame. For the left hand the grip's +X is the back of the
         * hand (OpenXR: away from the palm), -Z runs through the fist; the forearm lies behind the fist. */
        XrPosef grip;
        if (!LocateIn(g_gripSpace[0], when, &grip)) return false;
        Q gq = ToQ(grip.orientation);
        V3 n = QRot(gq, {1, 0, 0});
        V3 along = Norm(QRot(gq, {0, 0, -1}) - n * Dot(QRot(gq, {0, 0, -1}), n));
        V3 centre = ToV(grip.position) + n * 0.04f - along * 0.12f;
        V3 up = Norm(Cross(n, along));
        pose = ToPose(QFromAxes(along, up, n), centre);
    }
    *quad = {XR_TYPE_COMPOSITION_LAYER_QUAD};
    quad->layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
    quad->space = g_local;
    quad->eyeVisibility = XR_EYE_VISIBILITY_BOTH;
    quad->subImage.swapchain = g_panel.handle;
    quad->subImage.imageRect = {{0, 0}, {(int32_t)g_panel.width, (int32_t)g_panel.height}};
    quad->pose = pose;
    quad->size = {width, width * kPanelH / kPanelW};
    return true;
}

/* The HUD's parts (hud.cpp says where): pieces of one picture, see-through where the game drew nothing. */
static int HudLayers(const XrPosef& head, uint32_t parts, const XrCompositionLayerQuad* panel, XrCompositionLayerQuad* quads)
{
    if (!parts || !g_hudChain.handle || !g_hudChain.released) return 0;
    HudView v;
    v.head = head;
    v.now = NowSeconds();
    v.parts = parts;
    v.tanH = GameHudAcross();
    v.w = g_hudW; v.h = g_hudH;
    if (panel) { v.panel = true; v.panelPose = panel->pose; v.panelW = panel->size.width; v.panelH = panel->size.height; }
    HudQuad q[HUD_QUADS];
    int n = HudQuads(v, q);
    for (int i = 0; i < n; i++)
    {
        quads[i] = {XR_TYPE_COMPOSITION_LAYER_QUAD};
        quads[i].layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
        quads[i].space = q[i].inView ? g_view : g_local;
        quads[i].eyeVisibility = XR_EYE_VISIBILITY_BOTH;
        quads[i].subImage.swapchain = g_hudChain.handle;
        quads[i].subImage.imageRect = {{q[i].x, q[i].y}, {q[i].w, q[i].h}};
        quads[i].pose = q[i].pose;
        quads[i].size = {q[i].sx, q[i].sy};
    }
    return n;
}

/* The HUD's middle, taken off the pictures (hud.cpp HUD_OVER): as the game drew it, 30 m off at the place of the picture it goes
 * with - what it marks is far away, and a projection of its own would be one more the runtime turns. The bands are left out, unless
 * the HUD is the game's own; the stratagem list too while the codes float over the arm. */
static int MidLayers(XrCompositionLayerQuad* quads)
{
    const float far_ = 30;
    int k = 0;
    for (int e = 0; e < g_midEyes; e++)
    {
        const Chain& c = g_midChain[e];
        if (!g_midOn[e] || !c.released) continue;
        Q q = ToQ(g_midPose[e].orientation);
        V3 right = QRot(q, {1, 0, 0}), up = QRot(q, {0, 1, 0}), mid = ToV(g_midPose[e].position) + QRot(q, {0, 0, -1}) * far_;
        const Span& s = g_midSpan[e];
        /* (the game's own rows - health, compass, objectives, stamina - reach about 7% in from the top and the bottom; the bands taken
         * for the visor or the arm are 17%. Cut at those, a thing's marker near your feet, low in the view, went out of this layer
         * and back as the head moved: the user's "items on the floor flicker, hard to find". Cut at 9%.) */
        int w = (int)c.width, h = (int)c.height, rows = (int)lroundf((float)h * 0.09f), side = (int)((float)w * 0.30f), low = (int)((float)h * 0.75f);
        RECT r[2] = {{0, rows, w, h - rows}, {0, 0, 0, 0}};
        int n = 1;
        if (g_cfg.hud == HUD_GAME) r[0] = {0, 0, w, h};
        else if (HudListUp()) { r[0] = {side, rows, w, h - rows}; r[1] = {0, low, side, h - rows}; n = 2; }
        for (int i = 0; i < n; i++, k++)
        {
            quads[k] = {XR_TYPE_COMPOSITION_LAYER_QUAD};
            quads[k].layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
            quads[k].space = g_local;
            quads[k].eyeVisibility = g_midEyes == 1 ? XR_EYE_VISIBILITY_BOTH : e ? XR_EYE_VISIBILITY_RIGHT : XR_EYE_VISIBILITY_LEFT;
            quads[k].subImage.swapchain = c.handle;
            quads[k].subImage.imageRect = {{(int32_t)r[i].left, (int32_t)r[i].top}, {(int32_t)(r[i].right - r[i].left), (int32_t)(r[i].bottom - r[i].top)}};
            /* (the rectangle's middle as tangents of the camera's reach - lopsided, when the object held an eye's own) */
            float x = (float)(r[i].left + r[i].right) / (2.0f * (float)w) * (s.l + s.r) - s.l, y = s.t - (float)(r[i].top + r[i].bottom) / (2.0f * (float)h) * (s.t + s.b);
            V3 at = mid + right * (x * far_) + up * (y * far_);
            quads[k].pose = {g_midPose[e].orientation, {at.x, at.y, at.z}};
            quads[k].size = {(s.l + s.r) * far_ * (float)(r[i].right - r[i].left) / (float)w, (s.t + s.b) * far_ * (float)(r[i].bottom - r[i].top) / (float)h};
        }
    }
    return k;
}

/* Comfort vignette: head-locked (view space), 40 cm ahead, wide enough to cover the edges of the view. */
static bool VignetteLayer(XrCompositionLayerQuad* quad)
{
    if (!g_vignetteOn || !g_vignette.released) return false;
    *quad = {XR_TYPE_COMPOSITION_LAYER_QUAD};
    quad->layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
    quad->space = g_view;
    quad->eyeVisibility = XR_EYE_VISIBILITY_BOTH;
    quad->subImage.swapchain = g_vignette.handle;
    quad->subImage.imageRect = RectOf(g_vignette);
    quad->pose = {{0, 0, 0, 1}, {0, 0, -0.4f}};
    quad->size = {1.3f, 1.3f};
    return true;
}

void XrSetVignette(bool on) { InterlockedExchange(&g_vignetteOn, on ? 1 : 0); }

/* The blind: head-locked black over everything, in four steps, while the eye is where none should be - under the Helldiver's
 * feet, or the head pushed on past where the body lets it lean (the user: "try to not let the camera cross these thresholds
 * or show black instead of the behind the texture world"). */
void XrSetBlind(float amount) { InterlockedExchange(&g_blindLevel, (LONG)lroundf(Clampf(amount, 0, 1) * 4)); }
static bool BlindLayer(XrCompositionLayerQuad* quad)
{
    LONG level = g_blindLevel;
    if (level <= 0 || !g_blind.released) return false;
    *quad = {XR_TYPE_COMPOSITION_LAYER_QUAD};
    quad->layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
    quad->space = g_view;
    quad->eyeVisibility = XR_EYE_VISIBILITY_BOTH;
    quad->subImage.swapchain = g_blind.handle;
    quad->subImage.imageRect = {{g_blind.ax + (int32_t)(level - 1) * 4 + 1, g_blind.ay + 1}, {2, 2}};
    quad->pose = {{0, 0, 0, 1}, {0, 0, -0.2f}};
    quad->size = {2.0f, 2.0f};
    return true;
}

static volatile LONG g_screenHidden;
void XrHideScreen(bool hide) { InterlockedExchange(&g_screenHidden, hide ? 1 : 0); }
/* (0.36.1) the last picture of a scene around you kept while the game swaps its worlds and loads (nothing of a world can be
 * drawn then): a still view all around, not the small console the user called "a small floating screen" */
static volatile LONG g_keepAround;
void XrKeepAround(bool keep) { InterlockedExchange(&g_keepAround, keep ? 1 : 0); }

/* Menus: the game's own image, flat, at a fixed place in the room; as big as a 16:9 screen cinema_width_m wide whatever
 * its shape (0.16: the menus keep the square VR window, 1.8 m a side at the default 2.4). */
static bool CinemaLayer(XrCompositionLayerQuad* quad)
{
    /* (a picture to keep that is not there any more - play came between: the screen after all, never black) */
    if (g_screenHidden && (g_around || !g_keepAround)) return false;
    /* (the war table's sheet: its last picture stays between new ones - the game's own picture never stands in for it) */
    if (HudLayerMode() == HUD_WHOLE && !g_screenSheet) return false;
    const Chain& c = (g_screenNew || g_screenSheet) && g_screen.handle ? g_screen : g_eyeChain[0];
    if (!g_eyeReady[0] || !c.handle) return false;
    *quad = {XR_TYPE_COMPOSITION_LAYER_QUAD};
    if (g_screenSheet && &c == &g_screen) quad->layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
    quad->space = g_local;
    quad->eyeVisibility = XR_EYE_VISIBILITY_BOTH;
    quad->subImage.swapchain = c.handle;
    quad->subImage.imageRect = {{0, 0}, {(int32_t)c.width, (int32_t)c.height}};
    AcquireSRWLockShared(&g_poseLock);
    quad->pose = g_cinemaPose;
    float width = g_cinemaWidth;
    ReleaseSRWLockShared(&g_poseLock);
    float aspect = (float)c.width / (float)(c.height ? c.height : 1), w = width * sqrtf(aspect * 9.0f / 16.0f);
    quad->size = {w, w / aspect};
    return true;
}

/* ---------------------------------------------------------------------------------------------------------------- */
/* Timing */

volatile LONG g_xrSubmitTag = -1;   /* lab: the submitted image's pose was a marked one (1) or not (0); -1 no test */

static LONG64 g_qpcFreq;
static LONG64 Qpc()
{
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return c.QuadPart;
}
static LONG64 QpcFreq()
{
    if (!g_qpcFreq) { LARGE_INTEGER f; QueryPerformanceFrequency(&f); g_qpcFreq = f.QuadPart; }
    return g_qpcFreq;
}
static double QpcMs(LONG64 ticks) { return (double)ticks * 1000.0 / (double)QpcFreq(); }
static LONG64 MsQpc(double ms) { return (LONG64)(ms * (double)QpcFreq() / 1000.0); }
static LONG64 QpcNs(LONG64 ticks) { return (LONG64)(QpcMs(ticks) * 1e6); }

/* The runtime's clock against ours: its last predicted display time less our time when that wait returned, smoothed.
 * The game thread's "now" in the runtime's time is ours plus this; it differs from the runtime's true now by a
 * constant, which the measured prediction offset below takes up. */
static volatile LONG64 g_baseOrigin;
static void NoteWait(XrTime display)
{
    LONG64 o = (LONG64)display - QpcNs(Qpc());
    LONG64 cur = g_baseOrigin;
    if (!cur || llabs(o - cur) > 50000000) cur = o;
    else cur += (o - cur) / 8;
    InterlockedExchange64(&g_baseOrigin, cur);
}
static XrTime PredictBase()
{
    LONG64 o = g_baseOrigin;
    return o ? (XrTime)(o + QpcNs(Qpc())) : (XrTime)g_lastDisplayTime;
}

/* How far ahead of its base a pose is predicted: measured - each frame shown tells how far its pose's base was from the
 * display time it went out for. Until measured: one headset frame. */
static double g_predOffset = -1;
static double g_predSum, g_predSq;
static int g_predN;
static XrTime PredictAhead()
{
    if (g_predOffset >= 0) return (XrTime)g_predOffset;
    return (XrTime)g_lastPeriod;
}
static void NotePrediction(XrTime display, XrTime base)
{
    if (base <= 0 || display <= 0) return;
    double d = (double)(display - base);
    if (d < 0 || d > 2.5e8) return;
    if (g_predOffset < 0) g_predOffset = d;
    else g_predOffset += (d - g_predOffset) * 0.04;
    g_predSum += d;
    g_predSq += d * d;
    g_predN++;
}

/* the game's frame rate: presents a second */
static LONG64 g_lastPresentQpc;
static double g_presentMs, g_fpsNow;
static int g_presentN;
static void NotePresent()
{
    LONG64 now = Qpc();
    if (g_lastPresentQpc)
    {
        double ms = QpcMs(now - g_lastPresentQpc);
        g_presentMs += ms;
        g_presentN++;
        if (ms > 0 && ms < 500) g_fpsNow += (1000.0 / ms - g_fpsNow) * 0.05;
    }
    g_lastPresentQpc = now;
}
static double PresentRate()
{
    double r = g_presentN && g_presentMs > 0 ? 1000.0 * g_presentN / g_presentMs : 0;
    g_presentMs = 0;
    g_presentN = 0;
    return r;
}

/* ---------------------------------------------------------------------------------------------------------------- */
/* Which head pose a frame was rendered with */

static void NotePresentLatency(LONG64 wake);

static bool PickEntry(uint32_t* out)
{
    if (g_fifoTail == g_fifoHead) return false;
    /* the frame this present shows, by its DLSS runs (eyes.cpp) */
    uint32_t serial;
    if (EyesShown(&serial))
        for (uint32_t i = g_fifoHead; i != g_fifoTail; i++)
            if (g_fifo[i % 32].serial == serial) { *out = i; return true; }
    /* no run to tell by (the game's menus, another upscaler): a present each step, in order, so the oldest one finished -
     * the newest when they keep piling up (steps that were never presented) */
    static int piled;
    uint32_t done = (uint32_t)g_stepDone, n = 0, newest = g_fifoHead;
    *out = g_fifoHead;
    for (uint32_t i = g_fifoHead; i != g_fifoTail; i++)
        if ((int32_t)(g_fifo[i % 32].serial - done) <= 0) { newest = i; n++; }
    piled = n > 1 ? piled + 1 : 0;
    if (piled > 5) { *out = newest; piled = 0; }
    return true;
}

static uint32_t g_takeDone;  /* the last finished render step when this present took its pose */
/* lab marktest: the ring as the present saw it, before taking (marker probes) */
struct MarkSnap { uint32_t serial[12]; bool marked[12]; int n; uint32_t done, taken; bool takenMarked; };
static MarkSnap g_markSnap;
static volatile LONG g_markLeft;

static bool TakePose(PoseEntry* out)
{
    AcquireSRWLockExclusive(&g_ringLock);
    if (g_fifoTail - g_fifoHead > 28) g_fifoHead = g_fifoTail - 28;
    if (g_markLeft > 0)
    {
        MarkSnap& m = g_markSnap;
        m.n = 0;
        for (uint32_t i = g_fifoHead; i != g_fifoTail && m.n < 12; i++) { m.serial[m.n] = g_fifo[i % 32].serial; m.marked[m.n] = (g_fifo[i % 32].flags & POSE_MARKED) != 0; m.n++; }
        m.done = (uint32_t)g_stepDone;
    }
    uint32_t i = 0;
    g_takeDone = (uint32_t)g_stepDone;
    bool found = PickEntry(&i);
    if (found)
    {
        *out = g_fifo[i % 32];
        g_statDropped += i - g_fifoHead;
        g_fifoHead = i + 1;
        g_markSnap.taken = out->serial;
        g_markSnap.takenMarked = (out->flags & POSE_MARKED) != 0;
    }
    else { g_statEmpty++; g_markSnap.taken = 0; }
    ReleaseSRWLockExclusive(&g_ringLock);
    if (found) NotePresentLatency(out->wake);
    return found;
}

static void HandleEvents()
{
    XrEventDataBuffer event = {XR_TYPE_EVENT_DATA_BUFFER};
    while (p_xrPollEvent(g_instance, &event) == XR_SUCCESS)
    {
        if (event.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED)
        {
            g_state = ((XrEventDataSessionStateChanged*)&event)->state;
            LOG("session state %d", (int)g_state);
            if (g_state == XR_SESSION_STATE_FOCUSED) LogInteractionProfile();
            if (g_state == XR_SESSION_STATE_READY && !g_running)
            {
                XrSessionBeginInfo begin = {XR_TYPE_SESSION_BEGIN_INFO};
                begin.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
                XrResult r = p_xrBeginSession(g_session, &begin);
                if (XR_SUCCEEDED(r)) g_running = true;
                else LOG("xrBeginSession failed (%s)", XrStr(r));
            }
            else if (g_state == XR_SESSION_STATE_STOPPING && g_running)
            {
                InterlockedExchange(&g_active, 0);
                p_xrEndSession(g_session);
                g_running = false;
            }
            else if (g_state == XR_SESSION_STATE_LOSS_PENDING) { Again("the headset is gone"); return; }
            else if (g_state == XR_SESSION_STATE_EXITING)
            {
                LOG("the runtime ended the session; F11 starts it again");
                DestroySession();
                Off(XR_OFF_ENDED);
                return;
            }
        }
        else if (event.type == XR_TYPE_EVENT_DATA_INTERACTION_PROFILE_CHANGED) LogInteractionProfile();
        else if (event.type == XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING)
        {
            LOG("the OpenXR runtime is going away; F11 starts VR again once it is back");
            DestroySession();
            Off(XR_OFF_ENDED);
            return;
        }
        event = {XR_TYPE_EVENT_DATA_BUFFER};
    }
}

/* ---- the layers of a frame ---- */

struct LayerSet
{
    XrCompositionLayerProjectionView views[2];
    XrCompositionLayerProjection layer;
    XrCompositionLayerQuad laser, panel, cinema, vignette, blind, ovl[OVL_COUNT], hud[HUD_QUADS], mid[4];
    const XrCompositionLayerBaseHeader* list[11 + OVL_COUNT + HUD_QUADS];
    uint32_t count = 0;
    uint32_t dropped = 0;
    void Add(const void* layer) { if (count < g_maxLayers && count < sizeof list / sizeof *list) list[count++] = (const XrCompositionLayerBaseHeader*)layer; else dropped++; }
};

/* A picture's part that eye v sees, as the runtime has its view, and that view as the layer's field of view (Meta's runtime lays what
 * it is given over just that). A picture that does not reach that far all round is sent whole: there is nothing to cut. */
static void CropView(int v, const Span& s, XrCompositionLayerProjectionView* view)
{
    if (!g_viewsKnown) return;
    Span w = g_viewSpan[v];
    if (w.l > s.l || w.r > s.r || w.b > s.b || w.t > s.t) return;
    float W = (float)view->subImage.imageRect.extent.width, H = (float)view->subImage.imageRect.extent.height, pw = W / (s.l + s.r), ph = H / (s.t + s.b);
    int x0 = (int)lroundf((s.l - w.l) * pw), x1 = (int)lroundf((s.l + w.r) * pw), y0 = (int)lroundf((s.t - w.t) * ph), y1 = (int)lroundf((s.t + w.b) * ph);
    view->subImage.imageRect = {{x0, y0}, {x1 - x0, y1 - y0}};
    view->fov = {-atanf(s.l - (float)x0 / pw), atanf((float)x1 / pw - s.l), atanf(s.t - (float)y0 / ph), -atanf((float)y1 / ph - s.t)};
}

static void BuildLayers(Cmd& cmd, XrTime when, bool cinemaMode, LayerSet& ls)
{
    ls.count = 0;
    XrPosef head;
    bool haveHead = LocateIn(g_view, when, &head);
    bool around = cinemaMode && g_around && g_eyeReady[1];
    if (around || (!cinemaMode && g_eyeReady[0]))
    {
        for (int v = 0; v < 2; v++)
        {
            /* stereo: each eye its own picture, from its own place; mono: both the one, from the head (a menu's: the world
             * around it) */
            int from = around ? 1 : g_shownStereo && g_eyeReady[1] ? v : 0;
            const Chain& c = g_eyeChain[from];
            const Span& s = around ? g_aroundSpan : g_eyeSpan[from];
            ls.views[v] = {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW};
            ls.views[v].pose = around ? g_aroundPose : g_eyePose[from];
            ls.views[v].fov = {-atanf(s.l), atanf(s.r), atanf(s.t), -atanf(s.b)};
            ls.views[v].subImage.swapchain = c.handle;
            ls.views[v].subImage.imageRect = {{0, 0}, {(int32_t)c.width, (int32_t)c.height}};
            ls.views[v].subImage.imageArrayIndex = 0;
            if (g_cropViews) CropView(v, s, &ls.views[v]);
        }
        ls.layer = {XR_TYPE_COMPOSITION_LAYER_PROJECTION};
        ls.layer.space = g_local;
        ls.layer.viewCount = 2;
        ls.layer.views = ls.views;
        ls.Add(&ls.layer);
    }
    EnsureOverlayChains();
    UploadOverlays(cmd);
    Placed placed;
    if (g_placedOk) placed = g_placed;
    else PlacedNow(&placed);
    if (cinemaMode)
    {
        if (around && !g_screenHidden && !g_screenSheet && OverlayLayer(OVL_FRAME, placed, &ls.ovl[OVL_FRAME])) ls.Add(&ls.ovl[OVL_FRAME]);
        if (CinemaLayer(&ls.cinema)) ls.Add(&ls.cinema);
        for (int i = OVL_TAB; i <= OVL_NOTICE; i++) if (OverlayLayer(i, placed, &ls.ovl[i])) ls.Add(&ls.ovl[i]);
        return;
    }
    int mid = MidLayers(ls.mid);
    for (int i = 0; i < mid; i++) ls.Add(&ls.mid[i]);
    if (VignetteLayer(&ls.vignette)) ls.Add(&ls.vignette);
    bool panel = PanelLayer(when, placed, &ls.panel);
    int hud = haveHead ? HudLayers(head, placed.hud, panel ? &ls.panel : NULL, ls.hud) : 0;
    for (int i = 0; i < hud; i++) ls.Add(&ls.hud[i]);
    if (haveHead && LaserLayer(placed, head, &ls.laser)) ls.Add(&ls.laser);
    if (panel) { ls.Add(&ls.panel); g_statPanel++; }
    for (int i = 0; i < OVL_COUNT; i++)
        if (i != OVL_FRAME && OverlayLayer(i, placed, &ls.ovl[i])) ls.Add(&ls.ovl[i]);
    if (BlindLayer(&ls.blind)) ls.Add(&ls.blind);
}

static void EndFrame(const XrFrameState& frame, LayerSet& ls)
{
    if (ls.dropped)
    {
        static ULONGLONG next;
        if (GetTickCount64() >= next) { next = GetTickCount64() + 10000; LOG("xr: %u layers left out this frame: the runtime takes %u at most", ls.dropped, g_maxLayers); }
    }
    XrFrameEndInfo endInfo = {XR_TYPE_FRAME_END_INFO};
    endInfo.displayTime = frame.predictedDisplayTime;
    endInfo.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
    endInfo.layerCount = ls.count;
    endInfo.layers = ls.count ? ls.list : NULL;
    XrResult r = p_xrEndFrame(g_session, &endInfo);
    if (XR_FAILED(r)) { static int n; if (n++ < 20) LOG("xrEndFrame failed (%s)", XrStr(r)); }
    g_statFrames++;
    g_statLayers += ls.count > 0;
    if (ls.count && !g_firstLayerLogged) { g_firstLayerLogged = true; LOG("first frame in the headset (%ux%u)", g_eyeChain[0].width, g_eyeChain[0].height); }
    ULONGLONG now = GetTickCount64();
    if (g_statSince == 0) g_statSince = now;
    if (now - g_statSince >= 10000)
    {
        LOG("xr: %u headset frames in %.0f s, %u with the image, arm pad %u; poses skipped %u, missing %u; state %d",
            g_statFrames, (now - g_statSince) / 1000.0, g_statLayers, g_statPanel, g_statDropped, g_statEmpty, (int)g_state);
        g_statFrames = g_statLayers = g_statPanel = g_statDropped = g_statEmpty = 0;
        g_statSince = now;
    }
    InterlockedExchange(&g_active, g_running && (g_state == XR_SESSION_STATE_VISIBLE || g_state == XR_SESSION_STATE_FOCUSED) ? 1 : 0);
}

static void MarkProbe(IDXGISwapChain3* chain);

/* ---------------------------------------------------------------------------------------------------------------- */
/* The frame loop: the render thread copies each frame out; the frame thread feeds the headset */

static ID3D12Resource* g_cap[4];   /* each frame's copy: the one picture, or the left eye's */
static ID3D12Resource* g_capR[4];  /* ... and the second picture, when the game drew two (eyes.cpp) */
static ID3D12Resource* g_capHud[4]; /* ... and the HUD's bands, once there are any (hud.cpp) */
static ID3D12Resource* g_capWhole[4]; /* ... and its whole layer, at the war table (hud.cpp HUD_WHOLE) */
static UINT64 g_capW;
static UINT g_capH;
static DXGI_FORMAT g_capFormat;
static UINT64 g_capRead[4];        /* the frame thread's fence value after its last copy out of the slot */
static int g_capNext;
static HANDLE g_capNew;            /* set at each new copy: the frame thread waits for it when each picture is sent once */
/* depth: the game's depth of that frame was copied beside it (stereo.cpp); right: the right eye's picture (eyes.cpp) */
struct CapRecord
{
    int slot = -1;
    PoseEntry pose = {};
    uint32_t serial = 0;
    uint32_t w = 0, h = 0;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    bool depth = false, right = false, hud = false, whole = false;
};
static CapRecord g_capLatest;
static uint32_t g_capSerial, g_capShown;
static int g_capReading = -1;
static bool g_lastCinema;
static SRWLOCK g_capLock = SRWLOCK_INIT;
static HANDLE g_frameThread;
static volatile LONG g_frameStop;
static uint32_t g_statRepeats, g_statFreeFrames, g_statCapSkips;

static void FreeCaptures()
{
    for (auto& t : g_cap) { if (t) t->Release(); t = NULL; }
    for (auto& t : g_capR) { if (t) t->Release(); t = NULL; }
    for (auto& t : g_capHud) { if (t) t->Release(); t = NULL; }
    for (auto& t : g_capWhole) { if (t) t->Release(); t = NULL; }
    g_capW = 0;
    g_capH = 0;
    g_capFormat = DXGI_FORMAT_UNKNOWN;
    for (auto& v : g_capRead) v = 0;
    AcquireSRWLockExclusive(&g_capLock);
    g_capLatest = CapRecord();
    g_capReading = -1;
    ReleaseSRWLockExclusive(&g_capLock);
}

/* the back buffer's format family, so the eyes' pass can read a capture as sRGB (stereo.cpp) */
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

/* Four textures of the back buffer's size (its format family); remade when it changes (the window for menus and back),
 * once the frame thread no longer copies out of them. */
static bool EnsureCaptures(const D3D12_RESOURCE_DESC& bb)
{
    if (g_cap[0] && bb.Width == g_capW && bb.Height == g_capH && bb.Format == g_capFormat) return true;
    AcquireSRWLockExclusive(&g_capLock);
    g_capLatest.slot = -1;
    ReleaseSRWLockExclusive(&g_capLock);
    for (int i = 0; i < 200; i++)
    {
        AcquireSRWLockShared(&g_capLock);
        bool busy = g_capReading >= 0;
        ReleaseSRWLockShared(&g_capLock);
        if (!busy) break;
        Sleep(1);
    }
    UINT64 last = 0;
    for (UINT64 v : g_capRead) if (v > last) last = v;
    WaitCmd(g_cmdFrame, last);
    WaitCmd(g_cmdRender, g_cmdRender.value);
    for (auto& t : g_cap) { if (t) t->Release(); t = NULL; }
    for (auto& t : g_capR) { if (t) t->Release(); t = NULL; }
    for (auto& t : g_capHud) { if (t) t->Release(); t = NULL; }
    for (auto& t : g_capWhole) { if (t) t->Release(); t = NULL; }
    D3D12_HEAP_PROPERTIES heap = {D3D12_HEAP_TYPE_DEFAULT, D3D12_CPU_PAGE_PROPERTY_UNKNOWN, D3D12_MEMORY_POOL_UNKNOWN, 0, 0};
    D3D12_RESOURCE_DESC d = {};
    d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    d.Width = bb.Width;
    d.Height = bb.Height;
    d.DepthOrArraySize = 1;
    d.MipLevels = 1;
    d.Format = Typeless(bb.Format);
    d.SampleDesc.Count = 1;
    d.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    d.Flags = D3D12_RESOURCE_FLAG_NONE;
    for (int i = 0; i < 4; i++)
        if (FAILED(g_device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_COPY_SOURCE, NULL, __uuidof(ID3D12Resource), (void**)&g_cap[i])) ||
            FAILED(g_device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_COPY_SOURCE, NULL, __uuidof(ID3D12Resource), (void**)&g_capR[i])))
        {
            LOG("xr: the frame copies (%llux%u) could not be made", (unsigned long long)bb.Width, bb.Height);
            for (auto& t : g_cap) { if (t) t->Release(); t = NULL; }
            for (auto& t : g_capR) { if (t) t->Release(); t = NULL; }
            g_capW = 0;
            return false;
        }
    g_capW = bb.Width;
    g_capH = bb.Height;
    g_capFormat = bb.Format;
    for (auto& v : g_capRead) v = 0;
    LOG("xr: frame copies %llux%u, DXGI format %d", (unsigned long long)bb.Width, bb.Height, (int)bb.Format);
    return true;
}
void XrFrameSize(int* w, int* h) { *w = (int)g_capW; *h = (int)g_capH; }

static bool EnsureHudCaptures(ID3D12Resource* bands)
{
    if (g_capHud[3]) return true; /* (they go with the frames' copies: the same sizes) */
    D3D12_HEAP_PROPERTIES heap = {D3D12_HEAP_TYPE_DEFAULT, D3D12_CPU_PAGE_PROPERTY_UNKNOWN, D3D12_MEMORY_POOL_UNKNOWN, 0, 0};
    D3D12_RESOURCE_DESC d = bands->GetDesc();
    for (auto& t : g_capHud)
        if (!t && FAILED(g_device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_COPY_SOURCE, NULL, __uuidof(ID3D12Resource), (void**)&t)))
        { t = NULL; return false; }
    return true;
}

static bool EnsureWholeCaptures(ID3D12Resource* whole)
{
    if (g_capWhole[3]) return true; /* (the picture's size, as the frames' copies) */
    D3D12_HEAP_PROPERTIES heap = {D3D12_HEAP_TYPE_DEFAULT, D3D12_CPU_PAGE_PROPERTY_UNKNOWN, D3D12_MEMORY_POOL_UNKNOWN, 0, 0};
    D3D12_RESOURCE_DESC d = whole->GetDesc();
    for (auto& t : g_capWhole)
        if (!t && FAILED(g_device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_COPY_SOURCE, NULL, __uuidof(ID3D12Resource), (void**)&t)))
        { t = NULL; return false; }
    return true;
}

static volatile LONG g_capMade;
/* The render thread: this present's frame into a free copy, published with its pose. */
static bool CaptureFrame(IDXGISwapChain3* chain, const PoseEntry& pose)
{
    /* a frame drawn for both eyes whose right one did not come: the headset keeps the last pair - one picture for both
     * eyes between pairs flickers (0.24 did that) - four in a row at most */
    static int missed;
    ID3D12Resource* bb = NULL;
    if (FAILED(chain->GetBuffer(chain->GetCurrentBackBufferIndex(), __uuidof(ID3D12Resource), (void**)&bb))) return false;
    D3D12_RESOURCE_DESC desc = bb->GetDesc();
    ID3D12Resource* right = (pose.flags & POSE_BOTH) ? EyesRight() : NULL;
    if (right)
    {
        D3D12_RESOURCE_DESC r = right->GetDesc();
        if (r.Width != desc.Width || r.Height != desc.Height) right = NULL; /* (a resize between them) */
    }
    if (!(pose.flags & POSE_BOTH) || right || (pose.flags & POSE_CINEMA)) missed = 0; /* (a menu's screen goes on without the world around it) */
    else if (++missed <= 4) { bb->Release(); return false; }
    bool ok = false;
    if (EnsureCaptures(desc))
    {
        AcquireSRWLockShared(&g_capLock);
        int latest = g_capLatest.slot, reading = g_capReading;
        ReleaseSRWLockShared(&g_capLock);
        UINT64 done = g_cmdFrame.fence ? g_cmdFrame.fence->GetCompletedValue() : 0;
        int slot = -1;
        for (int i = 0; i < 4 && slot < 0; i++)
        {
            int s = (g_capNext + i) % 4;
            if (s != latest && s != reading && done >= g_capRead[s]) slot = s;
        }
        if (slot >= 0)
        {
            if (CopyInto(g_cmdRender, bb, D3D12_RESOURCE_STATE_PRESENT, g_cap[slot], D3D12_RESOURCE_STATE_COPY_SOURCE))
            {
                /* the right eye's picture of this frame beside it, when the game drew both (eyes.cpp) */
                bool haveRight = right && CopyInto(g_cmdRender, right, D3D12_RESOURCE_STATE_COPY_SOURCE, g_capR[slot], D3D12_RESOURCE_STATE_COPY_SOURCE);
                ID3D12Resource* bands = (pose.flags & POSE_CINEMA) ? NULL : HudBands((int)desc.Width, (int)desc.Height);
                bool haveHud = bands && EnsureHudCaptures(bands) && CopyInto(g_cmdRender, bands, D3D12_RESOURCE_STATE_COPY_SOURCE, g_capHud[slot], D3D12_RESOURCE_STATE_COPY_SOURCE);
                ID3D12Resource* whole = HudLayerMode() == ((pose.flags & POSE_CINEMA) ? HUD_WHOLE : HUD_OVER) ? HudWhole((int)desc.Width, (int)desc.Height) : NULL;
                bool haveWhole = whole && EnsureWholeCaptures(whole) && CopyInto(g_cmdRender, whole, D3D12_RESOURCE_STATE_COPY_SOURCE, g_capWhole[slot], D3D12_RESOURCE_STATE_COPY_SOURCE);
                /* the game's depth of this frame beside it (taken where DLSS got it, before this present) */
                bool depth = false;
                if ((pose.eye >= 0 || g_cfg.stereo == 2 || g_labTruth) && !(pose.flags & POSE_CINEMA) && BeginList(g_cmdRender))
                {
                    depth = StereoCopyDepth(g_cmdRender.list, slot);
                    if (depth) SubmitList(g_cmdRender);
                    else g_cmdRender.list->Close();
                }
                /* (one eye's picture without its depth: the other eye's cannot be made from it - the headset keeps the last pair) */
                static int noDepth;
                if (pose.eye < 0 || depth) noDepth = 0;
                else if (++noDepth <= 4) { bb->Release(); return false; }
                g_capNext = (slot + 1) % 4;
                AcquireSRWLockExclusive(&g_capLock);
                g_capLatest.slot = slot;
                g_capLatest.pose = pose;
                g_capLatest.serial = ++g_capSerial;
                g_capLatest.w = (uint32_t)desc.Width;
                g_capLatest.h = desc.Height;
                g_capLatest.format = desc.Format;
                g_capLatest.depth = depth;
                g_capLatest.right = haveRight;
                g_capLatest.hud = haveHud;
                g_capLatest.whole = haveWhole;
                ReleaseSRWLockExclusive(&g_capLock);
                InterlockedIncrement(&g_capMade);
                if (g_capNew) SetEvent(g_capNew);
                ok = true;
            }
        }
        else g_statCapSkips++;
    }
    bb->Release();
    return ok;
}

/* The render thread at each present. Its command lists (the copy, the marker test) share one
 * allocator per present, of three in turn: a present never waits for the GPU's work of the last two. */
static void PresentFrame(IDXGISwapChain3* chain)
{
    StereoPoll();
    NextFrame(g_cmdRender);
    PoseEntry pose = {};
    bool havePose = TakePose(&pose);
    Render2Note('P', g_takeDone, havePose ? pose.serial : 0, NULL);
    AcquireSRWLockShared(&g_xrLock);
    if (g_session && g_running)
    {
        if (!havePose)
        {
            /* nothing pushed (VR control off): the game's own view, at the head */
            XrPosef head;
            if (LocateIn(g_view, (XrTime)g_lastDisplayTime, &head)) { pose = PoseEntry(); pose.eye = -1; pose.pose = head; pose.fov = g_cfg.verticalFovDeg * kDeg; havePose = true; }
        }
        if (havePose) CaptureFrame(chain, pose);
    }
    ReleaseSRWLockShared(&g_xrLock);
    MarkProbe(chain);
}

/* (stereo=3) how many of the game's frames pass for one the headset is shown: with every second one shown, the eyes drawn by turns would
 * show one eye alone - so each is drawn as often in a row (game.cpp) */
static volatile LONG g_capTaken, g_perShown = 1;
int XrFramesPerShown() { return (int)g_perShown; }
static void CountShown()
{
    static double since = -1;
    double now = NowSeconds();
    if (since < 0) since = now;
    if (now - since < 0.5) return;
    since = now;
    LONG made = InterlockedExchange(&g_capMade, 0), taken = InterlockedExchange(&g_capTaken, 0);
    if (taken > 4) InterlockedExchange(&g_perShown, (LONG)Clampf((float)lroundf((float)made / (float)taken), 1, 4));
}

static bool TakeCapture(CapRecord* out)
{
    AcquireSRWLockExclusive(&g_capLock);
    bool fresh = g_capLatest.slot >= 0 && g_capLatest.serial != g_capShown;
    if (fresh) { *out = g_capLatest; g_capReading = out->slot; InterlockedIncrement(&g_capTaken); CountShown(); }
    ReleaseSRWLockExclusive(&g_capLock);
    return fresh;
}

static void DoneCapture(const CapRecord& rec, UINT64 readFence)
{
    AcquireSRWLockExclusive(&g_capLock);
    if (readFence) g_capRead[rec.slot] = readFence;
    g_capReading = -1;
    g_capShown = rec.serial;
    ReleaseSRWLockExclusive(&g_capLock);
}

/* the headset's beat for the pacing: when the frame thread's waits return, smoothed, and the period (QPC ticks) */
static volatile LONG64 g_beatQpc, g_beatPeriod;
static volatile LONG g_beatFresh, g_beatRepeat; /* headset frames with a new image / the old one again (pacing) */
/* the period the runtime asks for frames at, as given (not the display's): steady for 3 s, it is the cadence the headset takes
 * images on - Virtual Desktop's Synchronous Spacewarp asks for every second display frame, steadily */
static volatile LONG64 g_rawSteady;  /* that period while steady (QPC), else 0 */
static void NoteBeat(LONG64 now, XrDuration periodNs)
{
    LONG64 period = periodNs > 0 ? MsQpc((double)periodNs / 1e6) : 0;
    LONG64 beat = g_beatQpc;
    if (period <= 0) return;
    {
        static LONG64 raw, rawSince;
        if (!raw || llabs(period - raw) > raw / 50) { raw = period; rawSince = now; InterlockedExchange64(&g_rawSteady, 0); }
        else if (now - rawSince > MsQpc(3000.0)) InterlockedExchange64(&g_rawSteady, raw);
    }
    /* the display's own period: the shortest the runtime gave in the last 10 s. SteamVR gives a multiple of it while it
     * throttles a slow game (test10's log: 6.9, 13.9, 20.8 ... 41.7 ms); paced to that, the game was held as slow as the
     * throttle, which then stayed (24 to 36 frames a second) */
    static LONG64 base, baseSeen;
    if (!base || period <= base + base / 50) { if (!base || period < base) base = period; baseSeen = now; }
    else if (now - baseSeen > MsQpc(10000.0)) { base = period; baseSeen = now; }
    period = base;
    if (!beat || llabs(now - beat) > 8 * period) beat = now;
    else
    {
        /* the predicted beat nearest now, pulled a tenth of the way to the measured one (scheduling jitter) */
        LONG64 n = (now - beat + period / 2) / period;
        LONG64 predicted = beat + n * period;
        beat = predicted + (now - predicted) / 10;
    }
    InterlockedExchange64(&g_beatPeriod, period);
    InterlockedExchange64(&g_beatQpc, beat);
}

static bool AcquireImage(Chain& c, uint32_t* index)
{
    XrSwapchainImageAcquireInfo acquire = {XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
    XrSwapchainImageWaitInfo wait = {XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
    wait.timeout = 100000000;
    return XR_SUCCEEDED(p_xrAcquireSwapchainImage(c.handle, &acquire, index)) && XR_SUCCEEDED(p_xrWaitSwapchainImage(c.handle, &wait)) && *index < c.count;
}

/* Both eyes' pictures from the frame and its depth (stereo.cpp), into the eyes' images. */
/* The menus' flat screen holds up to twice the pixels the headset shows of it: thin lines and small letters came and went as the
 * head moved (a tester on a Quest 2, at the highest level: "flickering"). So it has its own picture with a half-size one
 * beside it - a second mip level - which the runtime takes from as it shrinks it. */
static void ScreenPicture(const CapRecord& rec)
{
    static bool failed;
    g_screenNew = false;
    DXGI_FORMAT f = g_eyeChain[0].format;
    if (g_screen.handle && (g_screen.width != rec.w || g_screen.height != rec.h || g_screen.format != f)) DestroyChain(g_screen);
    if (IsHdr(rec.format)) return; /* (the eye's picture of it, already turned into a plain one, stands in) */
    if (!g_screen.handle && !failed) failed = !MakeChain(g_screen, rec.w, rec.h, f, "menu screen", 2);
    /* (at the war table: the game's HUD layer alone, see-through - its cards, not its picture of the globe; a frame without
     * it keeps the last one) */
    bool sheet = rec.whole && g_capWhole[rec.slot];
    if (!sheet && HudLayerMode() == HUD_WHOLE) return;
    uint32_t at = 0;
    if (!g_screen.handle || !AcquireImage(g_screen, &at)) return;
    ID3D12Resource* image = g_screen.images[at];
    ID3D12Resource* from = sheet ? g_capWhole[rec.slot] : g_cap[rec.slot];
    bool ok = CopyInto(g_cmdFrame, from, D3D12_RESOURCE_STATE_COPY_SOURCE, image, D3D12_RESOURCE_STATE_RENDER_TARGET) && BeginList(g_cmdFrame);
    if (ok)
    {
        ok = StereoHalf(g_cmdFrame.list, rec.slot, from, image, f, rec.w, rec.h);
        if (ok) ok = SubmitList(g_cmdFrame);
        else g_cmdFrame.list->Close();
    }
    XrSwapchainImageReleaseInfo release = {XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
    p_xrReleaseSwapchainImage(g_screen.handle, &release);
    if (!ok) failed = true;
    g_screenNew = ok;
    if (ok) g_screenSheet = sheet;
}

/* a frame's picture into an eye's image: as it is, or an HDR one turned into a plain one */
static bool PictureInto(const CapRecord& rec, ID3D12Resource* from, ID3D12Resource* image, int which)
{
    if (!IsHdr(rec.format)) return CopyInto(g_cmdFrame, from, D3D12_RESOURCE_STATE_COPY_SOURCE, image, D3D12_RESOURCE_STATE_RENDER_TARGET);
    if (!BeginList(g_cmdFrame)) return false;
    if (!StereoTone(g_cmdFrame.list, rec.slot * 2 + which, from, rec.format, image, g_eyeChain[0].format, rec.w, rec.h)) { g_cmdFrame.list->Close(); return false; }
    return SubmitList(g_cmdFrame);
}

/* one eye's picture (the eyes drawn by turns) and the other's made from it (stereo.cpp) */
static bool TurnsInto(const CapRecord& rec, const uint32_t index[2], bool truth = false)
{
    if (!BeginList(g_cmdFrame)) return false;
    StereoTurnIn in;
    in.slot = rec.slot;
    in.serial = rec.serial;
    in.drawn = truth ? 0 : rec.pose.eye;
    in.bodies = rec.pose.bodies;
    in.color = g_cap[rec.slot];
    in.eye[0] = g_eyeChain[0].images[index[0]];
    in.eye[1] = g_eyeChain[1].images[index[1]];
    in.format = g_eyeChain[0].format;
    in.width = rec.w;
    in.height = rec.h;
    for (int e = 0; e < 2; e++) in.span[e] = rec.pose.spans ? rec.pose.span[e] : SpanOf(rec.pose.fov, (float)rec.w / (float)rec.h);
    in.right = rec.pose.right; in.up = rec.pose.up; in.ahead = rec.pose.ahead; in.at = rec.pose.at;
    in.eyeHalf = EyeHalf() / g_cfg.worldScale;
    in.zNear = rec.pose.zNear;
    in.zFar = rec.pose.zFar;
    in.nearest = g_cfg.stereoNearM;
    if (!(truth ? StereoTruth(g_cmdFrame.list, in, g_capR[rec.slot]) : StereoTurn(g_cmdFrame.list, in))) { g_cmdFrame.list->Close(); return false; }
    if (!SubmitList(g_cmdFrame)) return false;
    if (StereoSnapPending())
    {
        WaitCmd(g_cmdFrame, g_cmdFrame.value);
        StereoSnapDone(in.format != DXGI_FORMAT_B8G8R8A8_UNORM && in.format != DXGI_FORMAT_B8G8R8A8_UNORM_SRGB);
    }
    return true;
}

static bool WarpInto(const CapRecord& rec, const uint32_t index[2])
{
    if (!BeginList(g_cmdFrame)) return false;
    StereoWarpIn in;
    in.slot = rec.slot;
    in.color = g_cap[rec.slot];
    in.eye[0] = g_eyeChain[0].images[index[0]];
    in.eye[1] = g_eyeChain[1].images[index[1]];
    in.format = g_eyeChain[0].format;
    in.width = rec.w;
    in.height = rec.h;
    in.tanHalfV = tanf(rec.pose.fov * 0.5f);
    in.eyeHalf = EyeHalf() * g_cfg.stereoStrength / g_cfg.worldScale;
    in.zNear = rec.pose.zNear;
    in.zFar = rec.pose.zFar;
    in.nearest = g_cfg.stereoNearM;
    if (!StereoWarp(g_cmdFrame.list, in)) { g_cmdFrame.list->Close(); return false; }
    if (!SubmitList(g_cmdFrame)) return false;
    if (StereoSnapPending())
    {
        WaitCmd(g_cmdFrame, g_cmdFrame.value);
        StereoSnapDone(in.format != DXGI_FORMAT_B8G8R8A8_UNORM && in.format != DXGI_FORMAT_B8G8R8A8_UNORM_SRGB);
    }
    return true;
}

/* The frame thread, once per headset frame: wait, the newest frame copy into the eye's swapchain (stereo: both eyes'
 * pictures made from it), the layers, end. */
/* Each picture sent once (frame_generation): a program between the mod and the headset that makes pictures in between compares each with
 * the one before. The same one sent again - the mod does that whenever the game is slower than the headset, two frames of three in a
 * user's 3D log - shows it no movement, then twice as much: the testers' stutter at each turn of the head. So the frame thread goes
 * round once for each picture of the game's; with none for 100 ms (the game loads) the last one goes out again, so the headset's
 * software does not take the mod for gone. */
static volatile LONG g_statHeld;
static void WaitForPicture()
{
    if (!g_capNew) g_capNew = CreateEventW(NULL, FALSE, FALSE, NULL);
    for (int i = 0; i < 25 && g_capNew; i++)
    {
        AcquireSRWLockShared(&g_capLock);
        bool fresh = g_capLatest.slot >= 0 && g_capLatest.serial != g_capShown;
        ReleaseSRWLockShared(&g_capLock);
        if (fresh || g_frameStop) return;
        WaitForSingleObject(g_capNew, 4);
    }
    InterlockedIncrement(&g_statHeld);
}

static void FrameOnce()
{
    bool once = XrFrameGenOn();
    if (once) WaitForPicture();
    XrFrameWaitInfo wi = {XR_TYPE_FRAME_WAIT_INFO};
    XrFrameState fs = {XR_TYPE_FRAME_STATE};
    XrResult r = p_xrWaitFrame(g_session, &wi, &fs);
    /* A headset that went away and came back: Virtual Desktop's runtime then says "nothing to draw" until it gets a new session, with
     * the headset worn and the session focused, and without a word (its m_sessionLossPending). One new session is enough: while
     * the headset shows something else, the new one waits before it is visible. */
    static double deadSince = -1;
    bool dead = XR_FAILED(r) || (g_state == XR_SESSION_STATE_FOCUSED && !fs.shouldRender);
    if (!dead) deadSince = -1;
    else if (deadSince < 0) deadSince = NowSeconds();
    else if (NowSeconds() - deadSince > 2.5)
    {
        deadSince = -1;
        Again(XR_FAILED(r) ? "the headset's software answers with errors" : "the headset took no picture for 2.5 s");
        return;
    }
    if (XR_FAILED(r)) { static int n; if (n++ < 10) LOG("xrWaitFrame failed (%s)", XrStr(r)); Sleep(5); return; }
    NoteBeat(Qpc(), fs.predictedDisplayPeriod);
    NoteWait(fs.predictedDisplayTime);
    /* (the frame lock counts the headset's frames that got no new picture: sent once, they go by without a round of this thread) */
    if (once)
    {
        static LONG64 last;
        LONG64 now = Qpc(), period = g_beatPeriod;
        LONG n = last && period > 0 && now - last < MsQpc(500) ? (LONG)((now - last + period / 2) / period) - 1 : 0;
        if (n > 0) InterlockedExchangeAdd(&g_beatRepeat, n);
        last = now;
    }
    InterlockedExchange64(&g_lastDisplayTime, fs.predictedDisplayTime);
    InterlockedExchange64(&g_lastPeriod, fs.predictedDisplayPeriod);
    XrFrameBeginInfo bi = {XR_TYPE_FRAME_BEGIN_INFO};
    if (XR_FAILED(r = p_xrBeginFrame(g_session, &bi))) { static int n; if (n++ < 10) LOG("xrBeginFrame failed (%s)", XrStr(r)); return; }
    NextFrame(g_cmdFrame);
    CapRecord rec;
    bool fresh = TakeCapture(&rec);
    UINT64 readFence = 0;
    if (fresh && fs.shouldRender)
    {
        /* both eyes: the game drew them (eyes.cpp); stereo: each eye's made from the frame and its depth - neither for a
         * menu's flat screen or the lab's marker frame */
        bool flat = (rec.pose.flags & (POSE_CINEMA | POSE_MARKED)) != 0;
        bool both = rec.right && !flat, around = rec.right && (rec.pose.flags & (POSE_CINEMA | POSE_MARKED)) == POSE_CINEMA;
        bool made = !both && rec.depth && rec.pose.zNear > 0 && !flat && !IsHdr(rec.format), turns = made && rec.pose.eye >= 0;
        bool stereo = made && !turns && g_cfg.stereo == 2;
        int eyes = both || stereo || turns || around ? 2 : 1;
        uint32_t index[2] = {0, 0};
        bool acquired[2] = {false, false};
        for (int e = 0; e < eyes; e++)
            acquired[e] = EnsureEyeChain(e, rec.w, rec.h, rec.format) && AcquireImage(g_eyeChain[e], &index[e]);
        bool done = false;
        if (acquired[0] && (eyes == 1 || acquired[1]))
        {
            if (stereo) done = WarpInto(rec, index);
            else if (turns) done = TurnsInto(rec, index);
            else if (g_labTruth && both && rec.depth && !IsHdr(rec.format) && TurnsInto(rec, index, true)) done = true;
            else
            {
                done = PictureInto(rec, g_cap[rec.slot], g_eyeChain[0].images[index[0]], 0);
                if (both || around) done = done && PictureInto(rec, g_capR[rec.slot], g_eyeChain[1].images[index[1]], 1);
            }
        }
        XrSwapchainImageReleaseInfo release = {XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
        for (int e = 0; e < eyes; e++)
            if (acquired[e]) p_xrReleaseSwapchainImage(g_eyeChain[e].handle, &release);
        g_screenNew = false;
        if (!(rec.pose.flags & POSE_CINEMA)) g_screenSheet = false;
        if (done && (rec.pose.flags & POSE_CINEMA)) ScreenPicture(rec);
        if (done && rec.hud)
        {
            /* the HUD's bands into their own picture (hud.cpp) */
            int bw, bh;
            uint32_t at = 0;
            HudBandsSize((int)rec.w, (int)rec.h, &bw, &bh);
            if (g_hudChain.handle && ((int)g_hudChain.width != bw || (int)g_hudChain.height != bh)) DestroyChain(g_hudChain);
            const DXGI_FORMAT wants[2] = {DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, DXGI_FORMAT_R8G8B8A8_UNORM};
            static bool failed;
            if (!g_hudChain.handle && !failed)
            {
                DXGI_FORMAT f = PickFormat(wants, 2);
                failed = f == DXGI_FORMAT_UNKNOWN || !MakeChain(g_hudChain, (uint32_t)bw, (uint32_t)bh, f, "HUD");
            }
            if (g_hudChain.handle && AcquireImage(g_hudChain, &at))
            {
                g_hudChain.released = CopyInto(g_cmdFrame, g_capHud[rec.slot], D3D12_RESOURCE_STATE_COPY_SOURCE, g_hudChain.images[at], D3D12_RESOURCE_STATE_RENDER_TARGET) || g_hudChain.released;
                p_xrReleaseSwapchainImage(g_hudChain.handle, &release);
                g_hudW = (int)rec.w;
                g_hudH = (int)rec.h;
            }
        }
        if (done && !flat)
        {
            /* its middle, when it was taken off the pictures (hud.cpp HUD_OVER): from the camera its markers were placed for (game.cpp
             * Tick) - by turns, for the eye that camera stood at; the other eye keeps its own from a frame before */
            int slot = turns && rec.pose.hudCam && rec.pose.hudEye >= 0 ? rec.pose.hudEye : 0;
            if (!rec.whole) g_midOn[0] = g_midOn[1] = false;
            if (rec.whole && g_midEyes != (turns ? 2 : 1)) { g_midEyes = turns ? 2 : 1; g_midOn[0] = g_midOn[1] = false; }
            if (rec.whole && turns && !(rec.pose.hudCam && rec.pose.hudEye >= 0)) slot = -1; /* (not known: the eyes keep theirs) */
            uint32_t at = 0;
            static bool failed;
            Chain* c = slot >= 0 ? &g_midChain[slot] : NULL;
            if (c && rec.whole && c->handle && (c->width != rec.w || c->height != rec.h)) DestroyChain(*c);
            if (c && rec.whole && !c->handle && !failed)
            {
                const DXGI_FORMAT wants[2] = {DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, DXGI_FORMAT_R8G8B8A8_UNORM};
                DXGI_FORMAT f = PickFormat(wants, 2);
                failed = f == DXGI_FORMAT_UNKNOWN || !MakeChain(*c, rec.w, rec.h, f, slot ? "HUD's middle, the right eye's" : "HUD's middle");
            }
            if (c && rec.whole && c->handle && AcquireImage(*c, &at))
            {
                g_midOn[slot] = CopyInto(g_cmdFrame, g_capWhole[rec.slot], D3D12_RESOURCE_STATE_COPY_SOURCE, c->images[at], D3D12_RESOURCE_STATE_RENDER_TARGET);
                c->released = g_midOn[slot] || c->released;
                p_xrReleaseSwapchainImage(c->handle, &release);
                bool cam = rec.pose.hudCam && !g_midOld;
                g_midPose[slot] = cam ? rec.pose.hudPose : rec.pose.pose;
                g_midSpan[slot] = cam && rec.pose.hudLop ? rec.pose.hudSpan : SpanOf(cam ? rec.pose.hudFov : rec.pose.fov, (float)rec.w / (float)rec.h);
            }
        }
        if (done)
        {
            readFence = g_cmdFrame.value;
            g_placedOk = rec.pose.sealed;
            g_placed = rec.pose.placed;
            /* the world around a menu's screen: its last picture stays through a few frames without a new one */
            static int without;
            without = around ? 0 : without + 1;
            g_around = around || (g_around && (rec.pose.flags & POSE_CINEMA) && (((rec.pose.flags & POSE_BOTH) && without < 20) || g_keepAround));
            Span symmetric = SpanOf(rec.pose.fov, (float)rec.w / (float)rec.h);
            if (around) { g_aroundPose = rec.pose.pose; g_aroundSpan = rec.pose.spans ? rec.pose.span[0] : symmetric; }
            /* each eye where its picture was made from: the head's place, half the eyes' distance to either side */
            XrPosef head = rec.pose.pose;
            bool apart = both || turns;
            V3 right = QRot(ToQ(head.orientation), {1, 0, 0}) * (apart || (rec.pose.flags & POSE_BOTH) ? EyeHalf() : stereo ? EyeHalf() * g_cfg.stereoStrength / g_cfg.worldScale : 0.0f);
            for (int e = 0; e < 2; e++)
            {
                /* (the right eye's picture missing: both see the left's, from its place) */
                g_eyePose[e] = head;
                V3 p = ToV(head.position) + right * (e && (apart || stereo) ? 1.0f : -1.0f);
                g_eyePose[e].position = {p.x, p.y, p.z};
                /* (one eye's picture alone, drawn for one eye by turns: both see it, as far as it reaches) */
                g_eyeSpan[e] = !rec.pose.spans || flat ? symmetric : rec.pose.span[apart ? e : rec.pose.eye >= 0 ? rec.pose.eye : 0];
            }
            g_shownStereo = apart || stereo;
            g_eyeReady[0] = true;
            g_eyeReady[1] = g_eyeReady[1] || apart || stereo || around;
            g_lastCinema = (rec.pose.flags & POSE_CINEMA) != 0;
            NotePrediction(fs.predictedDisplayTime, rec.pose.base);
            if (g_xrSubmitTag >= 0 || g_markLeft > 0) InterlockedExchange(&g_xrSubmitTag, (rec.pose.flags & POSE_MARKED) ? 1 : 0);
        }
    }
    else if (!fresh) g_statRepeats++;
    InterlockedIncrement(fresh ? &g_beatFresh : &g_beatRepeat);
    if (fresh) DoneCapture(rec, readFence);
    LayerSet ls;
    if (fs.shouldRender) BuildLayers(g_cmdFrame, fs.predictedDisplayTime, g_lastCinema, ls);
    EndFrame(fs, ls);
    g_statFreeFrames++;
}

static double FreeRepeatRate()
{
    double r = g_statFreeFrames ? 100.0 * g_statRepeats / g_statFreeFrames : 0;
    g_statRepeats = g_statFreeFrames = 0;
    return r;
}

static DWORD WINAPI FrameThread(void*)
{
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    while (!g_frameStop)
    {
        if (!g_session || g_failed) { Sleep(5); continue; }
        HandleEvents();
        if (!g_session || !g_running) { Sleep(5); continue; }
        FrameOnce();
    }
    return 0;
}

static void StartFrameThread()
{
    if (g_frameThread) return;
    InterlockedExchange(&g_frameStop, 0);
    g_frameThread = CreateThread(NULL, 0, FrameThread, NULL, 0, NULL);
    if (g_frameThread) LOG("xr: the frame thread feeds the headset");
    else LOG("xr: the frame thread could not start");
}

static void StopFrameThread()
{
    if (!g_frameThread) return;
    InterlockedExchange(&g_frameStop, 1);
    if (WaitForSingleObject(g_frameThread, 3000) != WAIT_OBJECT_0) LOG("xr: the frame thread did not stop in time");
    CloseHandle(g_frameThread);
    g_frameThread = NULL;
    WaitCmd(g_cmdFrame, g_cmdFrame.value);
}

/* ---------------------------------------------------------------------------------------------------------------- */
/* The game's pacing (frame_lock)
 *
 * After each render step the game thread waits for its next frame's start: on the headset's beat (one game frame every
 * g_div headset frames), late enough that the head pose is fresh, early enough that the frame's image is presented a
 * margin before the beat the headset takes it on. How long a frame takes from its start to its present (L) is measured
 * on each present; the start's offset after the beat follows it: (offset + L) lands margin before a beat.
 *
 * g_div: 1 when the game keeps up with the headset (Virtual Desktop's 45 a second with Synchronous Spacewarp: the
 * 0.11 log's mission ran 59-65 unlocked), 2 when it does not but half the headset's rate is 45 or more (a 90 Hz headset),
 * else unlocked (the game as fast as it goes, max_fps its cap). Too many beats without a new image unlock it; fast enough
 * again, it is locked again. */

static LONG64 g_wake;              /* when the current game frame started (QPC) */
static LONG64 g_nextWake;          /* when the next one is due */
static int g_div;                  /* headset frames per game frame; 0 unlocked */
static bool g_paceArmed;            /* the lock was set up (frame_lock on) */
static double g_latMs = -1, g_latDev = 2;   /* L: start to present, ms (mean, mean deviation) */
static double g_offsetMs;           /* the start's offset after the beat */
static double g_probeAt, g_probeBack = 5, g_windowAt, g_upAt = -100, g_blindAt;
static int g_badWindows;            /* two-second windows in a row without enough new frames (a hitch makes one) */
static int g_probeFrom = -1;        /* trying a faster step: the step to fall back to (-1 none) */
static double g_paceTarget;         /* the frame rate the lock aims at: the headset's rate over the best step; 0 unknown */
bool XrPaceHolding() { return g_div > 0; }
float XrPaceTarget() { return (float)g_paceTarget; }
float XrGameRate() { return (float)g_fpsNow; }
static LONG g_windowFresh, g_windowRepeat;
static uint32_t g_paceLate, g_paceFrames;
static double g_paceWaitMs;
static HANDLE g_paceTimer;
static char g_paceStatus[32] = "";

static void NotePresentLatency(LONG64 wake)
{
    if (!wake) return;
    double ms = QpcMs(Qpc() - wake);
    if (ms <= 0 || ms > 250) return;
    if (g_latMs < 0) g_latMs = ms;
    g_latDev += (fabs(ms - g_latMs) - g_latDev) * 0.05;
    g_latMs += (ms - g_latMs) * 0.05;
}

static void SleepUntilQpc(LONG64 target)
{
    LONG64 now = Qpc();
    double left = QpcMs(target - now);
    if (left > 1.2)
    {
        if (!g_paceTimer) g_paceTimer = CreateWaitableTimerExW(NULL, NULL, 0x2 /* CREATE_WAITABLE_TIMER_HIGH_RESOLUTION */, TIMER_ALL_ACCESS);
        if (g_paceTimer)
        {
            LARGE_INTEGER due;
            due.QuadPart = -(LONGLONG)((left - 0.7) * 1e4); /* 100 ns units */
            if (SetWaitableTimer(g_paceTimer, &due, 0, NULL, NULL, FALSE)) WaitForSingleObject(g_paceTimer, (DWORD)(left + 5));
        }
        else Sleep((DWORD)(left - 1.0));
    }
    while (Qpc() < target) YieldProcessor();
}

static const char* StepName(int div)
{
    return div < 0 ? "starting" : div == 0 ? "unlocked" : div == 1 ? "a frame every headset frame" : div == 2 ? "a frame every second headset frame"
        : div == 3 ? "a frame every third headset frame" : "a frame every fourth headset frame";
}
/* The steps the lock may take (0.34): every 1st to 4th frame the headset takes, never under 29 a second - frames the
 * headset takes: while the runtime steadily asks for every second display frame (Virtual Desktop's spacewarp), a game frame
 * between two of those is shown unevenly. Up to 0.33 it went from every frame straight to unlocked unless
 * half the display's rate was 44 or more: at 72 or 60 Hz the lock never tried 36 or 30 a second (the user: "unlocked fps
 * seems very unstable ... and also when setting Hz below 90"). */
static bool StepOk(int div, double rate, int k) { return div >= k && div <= 4 && rate / div >= 29; }
static int FirstStep(double rate, int k) { for (int d = 1; d <= 4; d++) if (StepOk(d, rate, k)) return d; return 0; }
static int SlowerStep(int div, double rate, int k) { for (int d = div + 1; d <= 4; d++) if (StepOk(d, rate, k)) return d; return 0; }
static int FasterStep(int div, double rate, int k) { for (int d = (div ? div : 5) - 1; d >= 1; d--) if (StepOk(d, rate, k)) return d; return 0; }
/* (stereo=3) both eyes drawn for a while - the gun up to the eye: a frame costs as much as with 3D on, and back. The lock steps along at
 * once, to the step each had last; else it fell behind for seconds (56 of 90 frames new), and back down took the slow step for good: a
 * frame's own time at that step says nothing of the faster one (the 0.39 lab). */
static volatile LONG g_paceHeavy;
void XrPaceHeavy(bool heavy) { InterlockedExchange(&g_paceHeavy, heavy ? 1 : 0); }
static void SetDiv(int div, const char* why);
static void HeavySteps(double rate, int k)
{
    static bool was;
    static int light, heavy;
    bool now = g_paceHeavy != 0;
    if (now == was) return;
    was = now;
    if (g_div <= 0) return;
    if (now)
    {
        light = g_div;
        int d = heavy > g_div && StepOk(heavy, rate, k) ? heavy : SlowerStep(g_div, rate, k);
        if (d > 0) SetDiv(d, "both eyes drawn while aiming");
    }
    else
    {
        heavy = g_div;
        if (light > 0 && light < g_div && StepOk(light, rate, k)) SetDiv(light, "one eye a frame again");
    }
    g_probeFrom = -1;
    g_badWindows = 0;
}
static void SetDiv(int div, const char* why)
{
    if (div == g_div) return;
    LOG("pacing: %s -> %s (%s)", StepName(g_div), StepName(div), why);
    g_div = div;
    g_nextWake = 0;
    g_windowFresh = g_windowRepeat = 0;
    g_windowAt = NowSeconds();
}

void XrPaceGame()
{
    LONG64 now = Qpc();
    LONG64 period = g_beatPeriod, beat = g_beatQpc;
    /* the cadence the headset takes images on: the runtime's own period while steady (spacewarp: every second display frame;
     * the beat follows the frames it takes), else the display's */
    LONG64 steady = g_rawSteady;
    if (steady > period + period / 50 && steady < 5 * period) period = steady;
    bool live = g_frameThread && XrActive() && period > 0 && beat && now - beat < 4 * period;
    double nowS = NowSeconds();
    if (!live) { g_wake = now; g_nextWake = 0; snprintf(g_paceStatus, sizeof g_paceStatus, "%.0f FPS", g_fpsNow); return; }
    double periodMs = QpcMs(period), rate = 1000.0 / periodMs;

    /* the step: the fastest worth having at this headset rate (a 45 Hz headset: every frame; 90: every second one, as
     * a runtime's own spacewarp would), stepped down while the game cannot keep up, tried again now and then */
    LONG fresh = InterlockedExchange(&g_beatFresh, 0), repeat = InterlockedExchange(&g_beatRepeat, 0);
    g_windowFresh += fresh;
    g_windowRepeat += repeat;
    /* (the fastest step allowed: every frame - or every second one while a frame generator makes the ones between; VectorXR says the
     * longer period itself) */
    const int k = XrFrameGenOn() && rate > 65 && strcmp(g_genLayer, "VectorXR") ? 2 : 1;
    int best = FirstStep(rate, k);
    if (g_div > 0 && !StepOk(g_div, rate, k)) { int d = SlowerStep(g_div, rate, k); SetDiv(d ? d : FirstStep(rate, k), "the headset's rate changed"); }
    if (g_cfg.frameLock && g_paceArmed) HeavySteps(rate, k);
    g_paceTarget = g_div > 0 ? rate / g_div : best > 0 ? rate / best : 0;
    /* menus (the flat screen) are no test of the faster step: none is tried there, and leaving them the tries start
     * over (0.16's lab: tries failing in the menus had put the next one 120 s away, and the mission began unlocked) */
    static bool wasCinema;
    bool cinema = g_lastCinema;
    if (wasCinema && !cinema) { g_probeBack = 5; g_probeAt = nowS + 3; }
    {
        static int level = -9, eyes = -9;
        if (level != g_cfg.graphics || eyes != g_cfg.stereo) { if (level != -9) g_blindAt = g_probeAt = nowS + 3; level = g_cfg.graphics; eyes = g_cfg.stereo; }
        if (wasCinema && !cinema) g_blindAt = nowS + 3;
    }
    wasCinema = cinema;
    if (!g_cfg.frameLock)
    {
        if (g_paceArmed) { SetDiv(0, "F5 / frame_lock=0"); g_paceArmed = false; }
    }
    else if (!g_paceArmed) { g_paceArmed = true; g_probeFrom = -1; g_probeBack = 5; g_div = -1; SetDiv(best, "frame_lock"); }
    else if (g_div != best && g_probeFrom < 0 && !cinema)
    {
        /* Unlocked, the game's own rate says whether the lock can hold: tried once it has been there for a second and a
         * half, not before. (Up to 0.25 it was tried every 15 to 120 s whatever the rate: two seconds of stutter each time,
         * and up to two minutes unlocked after the game was fast enough again.) */
        /* unlocked: the fastest step the game's own rate reaches; locked: the next faster one, tried now and then */
        static double fastSince = -1;
        int to = g_div == 0 ? 0 : FasterStep(g_div, rate, k);
        if (g_div == 0)
            for (int d = 1; d <= 4 && !to; d++) if (StepOk(d, rate, k) && g_fpsNow >= rate / d * 0.99) to = d;
        /* locked: a frame's own time (start to present) must fit the faster step's with room to spare - not tried blind
         * (0.34's lab at 60 Hz: 30 a second held, 60 was tried every 5 s, held for a window, fell again: a stutter each time) */
        bool fits = g_div > 0 && to > 0 && g_latMs > 0 && g_latMs + 2 * g_latDev < periodMs * to * 0.92;
        /* (But at a slow step a frame's time grows to fill it - 33.8 ms at every third of 90 Hz, where the game made 51 a second
         * unlocked: the faster step never looked as if it fitted, and the lock stayed slow for good (the 0.39 lab). So it is also
         * tried blind where frames may have got cheaper: 3 s after another graphics level, 3D or a menu, and 20 s after a fall - once
         * each time.) */
        bool blind = g_div > 0 && to > 0 && g_blindAt > 0 && nowS >= g_blindAt;
        bool fast = to > 0 && (g_div > 0 ? fits || blind : g_fpsNow >= rate / to * 0.99);
        fastSince = !fast ? -1 : fastSince < 0 ? nowS : fastSince;
        if (fast && nowS - fastSince > 1.5 && nowS >= g_probeAt)
        {
            fastSince = -1;
            g_probeFrom = g_div;
            g_upAt = nowS;
            char why[64];
            snprintf(why, sizeof why, g_div == 0 ? "the game makes %.0f a second" : "trying %.0f a second%s", g_div == 0 ? g_fpsNow : rate / to, g_div > 0 && !fits ? " (blind)" : "");
            SetDiv(to, why);
        }
    }
    if (nowS - g_windowAt >= 2.0)
    {
        LONG total = g_windowFresh + g_windowRepeat;
        if (g_div > 0 && total > 20)
        {
            /* locked to every g_div-th headset frame: a new image is due on 1 / g_div of them */
            double want = (double)total / g_div, got = (double)g_windowFresh;
            bool bad = got < want * 0.9, probing = g_probeFrom >= 0;
            g_badWindows = bad ? g_badWindows + 1 : 0;
            /* a retry of the faster step must hold from its first window; otherwise two bad windows (a hitch makes one) */
            if ((probing && bad) || g_badWindows >= 2 || got < want * 0.5)
            {
                g_badWindows = 0;
                int down = probing ? g_probeFrom : SlowerStep(g_div, rate, k);
                char why[96];
                snprintf(why, sizeof why, "%s: %.0f of %.0f frames new", probing ? "the faster step did not hold" : "the game did not keep up", got, want);
                SetDiv(down, why);
                /* (a faster step that fell within 30 s of being taken: the next try waits twice as long) */
                if (probing || nowS - g_upAt < 30) g_probeBack = fmin(g_probeBack * 2, 120);
                g_probeFrom = -1;
                g_probeAt = nowS + g_probeBack;
                g_blindAt = probing ? 0 : nowS + 20; /* (a try that fell waits for the next change: 90 a second, which this game never makes, cost two uneven seconds each time) */
            }
            else if (probing && !bad) { LOG("pacing: the faster step holds (%.0f of %.0f frames new)", got, want); g_probeFrom = -1; g_blindAt = 0; }
            if (!bad && g_div > 0 && nowS - g_upAt > 60) g_probeBack = 5;
        }
        g_windowFresh = g_windowRepeat = 0;
        g_windowAt = nowS;
    }

    if (g_div == 0)
    {
        /* unlocked: only the cap */
        if (g_cfg.maxFps > 0 && g_wake)
        {
            LONG64 due = g_wake + MsQpc(1000.0 / g_cfg.maxFps);
            if (now < due) SleepUntilQpc(due);
        }
        g_wake = Qpc();
        snprintf(g_paceStatus, sizeof g_paceStatus, "%.0f FPS", g_fpsNow);
        return;
    }

    /* the start's offset after the beat: the frame's present (offset + L) a margin before a beat */
    double margin = Clampf((float)(2.5 * g_latDev + 1.5), 2.0f, (float)(0.4 * periodMs));
    double want = g_latMs > 0 ? periodMs - fmod(g_latMs + margin, periodMs) : 0;
    if (want >= periodMs - 0.5) want = 0;
    double step = want - g_offsetMs;
    if (fabs(step) > periodMs * 0.5) step = step > 0 ? step - periodMs : step + periodMs; /* the short way round */
    g_offsetMs += Clampf((float)step, -0.5f, 0.5f);
    if (g_offsetMs < 0) g_offsetMs += periodMs;
    if (g_offsetMs >= periodMs) g_offsetMs -= periodMs;

    /* the next start on the beat grid (beat + offset + n periods), g_div periods after the last */
    LONG64 grid0 = beat + MsQpc(g_offsetMs);
    LONG64 due = g_nextWake;
    if (!due || due < now - 2 * period * g_div || due > now + 3 * period * g_div)
    {
        LONG64 n = (now - grid0) / period + 1;
        due = grid0 + n * period;
    }
    else
    {
        /* snapped to the grid (the headset's clock drifts against ours) */
        LONG64 rel = due - grid0;
        LONG64 n = rel >= 0 ? (rel + period / 2) / period : -((-rel + period / 2) / period);
        due = grid0 + n * period;
    }
    g_paceFrames++;
    if (now < due)
    {
        LONG64 t0 = Qpc();
        SleepUntilQpc(due);
        g_paceWaitMs += QpcMs(Qpc() - t0);
    }
    else g_paceLate++;
    g_wake = Qpc();
    g_nextWake = due + period * g_div;
    snprintf(g_paceStatus, sizeof g_paceStatus, "%.0f FPS LOCKED", rate / g_div);
}

const char* XrPaceStatus() { return g_paceStatus; }

static void PaceStats()
{
    if (!g_paceFrames && g_div != 0) return;
    LOG("pacing: %s; a frame takes %.1f ms (+- %.1f) from its start to its present; it starts %.1f ms after the beat; %u of %u "
        "frames started late; %.1f ms waited per frame",
        StepName(g_div), g_latMs, g_latDev,
        g_offsetMs, g_paceLate, g_paceFrames, g_paceFrames ? g_paceWaitMs / g_paceFrames : 0.0);
    g_paceLate = g_paceFrames = 0;
    g_paceWaitMs = 0;
}

/* ---- lab marktest: which game frame each present shows ----
 * Tick moves the game camera 3 km up on every 7th push (a frame of empty sky or space); each present's centre is read
 * back (a few frames later, so nothing waits) and written with what the pose queue held when the present took its
 * pose, to lab\marktest.csv. */
static ID3D12Resource* g_markBuf;
struct MarkSlot { bool used; UINT64 fence; MarkSnap snap; uint32_t present; DXGI_FORMAT format; };
static MarkSlot g_markSlot[32];
static int g_markNext;
static uint32_t g_markPresent;
static FILE* g_markFile;
static char g_markPath[MAX_PATH];

void XrMarkTest(int presents, const char* csvPath)
{
    snprintf(g_markPath, sizeof g_markPath, "%s", csvPath);
    InterlockedExchange(&g_markLeft, presents);
    LOG("lab: marktest for %d presents -> %s", presents, csvPath);
}
bool XrMarkTestActive() { return g_markLeft > 0; }

static void MarkProbe(IDXGISwapChain3* chain)
{
    bool pending = false;
    for (auto& m : g_markSlot) pending |= m.used;
    if (g_markLeft <= 0 && !pending) return;
    if (!g_device || !g_cmdRender.fence) return;
    if (!g_markBuf)
    {
        D3D12_HEAP_PROPERTIES heap = {D3D12_HEAP_TYPE_READBACK, D3D12_CPU_PAGE_PROPERTY_UNKNOWN, D3D12_MEMORY_POOL_UNKNOWN, 0, 0};
        D3D12_RESOURCE_DESC buf = {};
        buf.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        buf.Width = 32 * 1024;
        buf.Height = 1; buf.DepthOrArraySize = 1; buf.MipLevels = 1; buf.SampleDesc.Count = 1;
        buf.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        if (FAILED(g_device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buf, D3D12_RESOURCE_STATE_COPY_DEST, NULL, __uuidof(ID3D12Resource), (void**)&g_markBuf)))
        { InterlockedExchange(&g_markLeft, 0); return; }
    }
    if (g_markLeft > 0 && !g_markFile)
    {
        g_markFile = fopen(g_markPath, "w");
        if (g_markFile) fprintf(g_markFile, "present,lum,taken,takenMarked,done,ring\n");
    }
    /* finished probes */
    UINT64 completed = g_cmdRender.fence->GetCompletedValue();
    uint8_t* mem = NULL;
    D3D12_RANGE all = {0, 32 * 1024};
    bool mapped = false;
    for (int i = 0; i < 32; i++)
    {
        MarkSlot& m = g_markSlot[i];
        if (!m.used || completed < m.fence) continue;
        if (!mapped) { mapped = SUCCEEDED(g_markBuf->Map(0, &all, (void**)&mem)); if (!mapped) break; }
        double sum = 0;
        for (int y = 0; y < 4; y++)
            for (int x = 0; x < 4; x++)
            {
                const uint8_t* p = mem + i * 1024 + y * 256 + x * 4;
                sum += (p[0] + p[1] + p[2]) / 3.0;
            }
        if (g_markFile)
        {
            fprintf(g_markFile, "%u,%.1f,%u,%d,%u,", m.present, sum / 16, m.snap.taken, m.snap.takenMarked ? 1 : 0, m.snap.done);
            for (int k = 0; k < m.snap.n; k++) fprintf(g_markFile, "%s%u%s", k ? " " : "", m.snap.serial[k], m.snap.marked[k] ? "m" : "");
            fprintf(g_markFile, "\n");
        }
        m.used = false;
    }
    if (mapped) { D3D12_RANGE none = {0, 0}; g_markBuf->Unmap(0, &none); }
    if (g_markLeft <= 0)
    {
        bool still = false;
        for (auto& m : g_markSlot) still |= m.used;
        if (!still && g_markFile) { fclose(g_markFile); g_markFile = NULL; LOG("lab: marktest done"); }
        return;
    }
    /* this present's centre */
    MarkSlot& m = g_markSlot[g_markNext];
    if (m.used) return;
    ID3D12Resource* bb = NULL;
    if (FAILED(chain->GetBuffer(chain->GetCurrentBackBufferIndex(), __uuidof(ID3D12Resource), (void**)&bb))) return;
    D3D12_RESOURCE_DESC desc = bb->GetDesc();
    if (BeginList(g_cmdRender))
    {
        D3D12_RESOURCE_BARRIER b[2];
        Barrier(bb, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_SOURCE, &b[0]);
        Barrier(bb, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PRESENT, &b[1]);
        g_cmdRender.list->ResourceBarrier(1, &b[0]);
        D3D12_TEXTURE_COPY_LOCATION dst = {}, src = {};
        dst.pResource = g_markBuf;
        dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        dst.PlacedFootprint.Offset = (UINT64)g_markNext * 1024;
        dst.PlacedFootprint.Footprint = {desc.Format, 4, 4, 1, 256};
        src.pResource = bb;
        src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        UINT cx = (UINT)(desc.Width / 2), cy = desc.Height / 2;
        D3D12_BOX box = {cx - 2, cy - 2, 0, cx + 2, cy + 2, 1};
        g_cmdRender.list->CopyTextureRegion(&dst, 0, 0, 0, &src, &box);
        g_cmdRender.list->ResourceBarrier(1, &b[1]);
        if (SubmitList(g_cmdRender))
        {
            m.used = true;
            m.fence = g_cmdRender.value;
            m.snap = g_markSnap;
            m.present = ++g_markPresent;
            m.format = desc.Format;
            g_markNext = (g_markNext + 1) % 32;
            InterlockedDecrement(&g_markLeft);
        }
    }
    bb->Release();
}

/* ---- lab snapshots: the presented frame as a BMP (half size, or full) ---- */

static volatile LONG g_snapRequest;
static char g_snapPath[MAX_PATH];
static bool g_snapFull;
static ID3D12Resource* g_snapOf; /* lab: another texture than the back buffer, in the state g_snapOfState */
static D3D12_RESOURCE_STATES g_snapOfState;
void XrRequestSnapshot(const char* path, bool full)
{
    strncpy(g_snapPath, path, MAX_PATH - 1);
    g_snapFull = full;
    g_snapOf = NULL;
    InterlockedExchange(&g_snapRequest, 1);
}
void XrRequestSnapshotOf(ID3D12Resource* texture, int state, const char* path)
{
    strncpy(g_snapPath, path, MAX_PATH - 1);
    g_snapFull = false;
    g_snapOf = texture;
    g_snapOfState = (D3D12_RESOURCE_STATES)state;
    InterlockedExchange(&g_snapRequest, 1);
}
bool XrSnapshotPending() { return g_snapRequest != 0; }
ID3D12Device* XrDevice() { return g_device; }

static IDXGISwapChain3* volatile g_chainSeen; /* the game's swap chain, as last presented */
ID3D12CommandQueue* XrGameQueue() { return g_queue; }
ID3D12Resource* XrBackBuffer(int i)
{
    /* (not kept: the swap chain keeps it) */
    IDXGISwapChain3* chain = g_chainSeen;
    ID3D12Resource* r = NULL;
    if (!chain || FAILED(chain->GetBuffer((UINT)i, __uuidof(ID3D12Resource), (void**)&r))) return NULL;
    r->Release();
    return r;
}


static void TakeSnapshot(IDXGISwapChain3* chain)
{
    ID3D12Device* dev = NULL;
    ID3D12Resource* bb = NULL;
    ID3D12CommandQueue* queue = QueueOf(chain);
    if (!queue || FAILED(chain->GetDevice(__uuidof(ID3D12Device), (void**)&dev))) { LOG("lab: snapshot: no device or queue"); return; }
    if (g_snapOf) { bb = g_snapOf; bb->AddRef(); }
    else if (FAILED(chain->GetBuffer(chain->GetCurrentBackBufferIndex(), __uuidof(ID3D12Resource), (void**)&bb))) { dev->Release(); return; }
    D3D12_RESOURCE_DESC desc = bb->GetDesc();
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp;
    UINT rows = 0;
    UINT64 rowSize = 0, total = 0;
    dev->GetCopyableFootprints(&desc, 0, 1, 0, &fp, &rows, &rowSize, &total);
    D3D12_HEAP_PROPERTIES heap = {D3D12_HEAP_TYPE_READBACK, D3D12_CPU_PAGE_PROPERTY_UNKNOWN, D3D12_MEMORY_POOL_UNKNOWN, 0, 0};
    D3D12_RESOURCE_DESC buf = {};
    buf.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    buf.Width = total;
    buf.Height = 1; buf.DepthOrArraySize = 1; buf.MipLevels = 1; buf.SampleDesc.Count = 1;
    buf.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ID3D12Resource* readback = NULL;
    ID3D12CommandAllocator* alloc = NULL;
    ID3D12GraphicsCommandList* list = NULL;
    ID3D12Fence* fence = NULL;
    HANDLE ev = CreateEventW(NULL, FALSE, FALSE, NULL);
    bool ok = SUCCEEDED(dev->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buf, D3D12_RESOURCE_STATE_COPY_DEST, NULL, __uuidof(ID3D12Resource), (void**)&readback)) &&
        SUCCEEDED(dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, __uuidof(ID3D12CommandAllocator), (void**)&alloc)) &&
        SUCCEEDED(dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc, NULL, __uuidof(ID3D12GraphicsCommandList), (void**)&list)) &&
        SUCCEEDED(dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, __uuidof(ID3D12Fence), (void**)&fence));
    if (ok)
    {
        D3D12_RESOURCE_BARRIER b[2];
        D3D12_RESOURCE_STATES rest = g_snapOf ? g_snapOfState : D3D12_RESOURCE_STATE_PRESENT;
        Barrier(bb, rest, D3D12_RESOURCE_STATE_COPY_SOURCE, &b[0]);
        Barrier(bb, D3D12_RESOURCE_STATE_COPY_SOURCE, rest, &b[1]);
        bool transition = !g_snapOf || g_snapOfState != D3D12_RESOURCE_STATE_COPY_SOURCE;
        if (transition) list->ResourceBarrier(1, &b[0]);
        D3D12_TEXTURE_COPY_LOCATION dst = {}, src = {};
        dst.pResource = readback;
        dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        dst.PlacedFootprint = fp;
        src.pResource = bb;
        src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        list->CopyTextureRegion(&dst, 0, 0, 0, &src, NULL);
        if (transition) list->ResourceBarrier(1, &b[1]);
        list->Close();
        ID3D12CommandList* lists[] = {list};
        queue->ExecuteCommandLists(1, lists);
        queue->Signal(fence, 1);
        fence->SetEventOnCompletion(1, ev);
        WaitForSingleObject(ev, 2000);
        uint8_t* mem = NULL;
        D3D12_RANGE range = {0, (SIZE_T)total};
        if (SUCCEEDED(readback->Map(0, &range, (void**)&mem)))
        {
            /* 24-bit, bottom-up; R8G8B8A8 (28/29) has red first, B8G8R8A8 (87/91) blue first */
            bool rgb = desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM || desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB || desc.Format == DXGI_FORMAT_R8G8B8A8_TYPELESS;
            int k = g_snapFull ? 1 : 2;
            int w = (int)desc.Width / k, h = (int)desc.Height / k, stride = (w * 3 + 3) & ~3;
            uint8_t* img = (uint8_t*)calloc((size_t)stride * h + 54, 1);
            if (img)
            {
                uint8_t* hdr = img;
                uint32_t fileSize = 54 + (uint32_t)stride * h;
                memcpy(hdr, "BM", 2); memcpy(hdr + 2, &fileSize, 4);
                uint32_t v = 54; memcpy(hdr + 10, &v, 4); v = 40; memcpy(hdr + 14, &v, 4);
                memcpy(hdr + 18, &w, 4); memcpy(hdr + 22, &h, 4);
                uint16_t planes = 1, bpp = 24; memcpy(hdr + 26, &planes, 2); memcpy(hdr + 28, &bpp, 2);
                for (int y = 0; y < h; y++)
                    for (int x = 0; x < w; x++)
                    {
                        int sum[3] = {0, 0, 0};
                        for (int dy = 0; dy < k; dy++)
                            for (int dx = 0; dx < k; dx++)
                            {
                                const uint8_t* p = mem + fp.Offset + (size_t)(y * k + dy) * fp.Footprint.RowPitch + (size_t)(x * k + dx) * 4;
                                for (int c = 0; c < 3; c++) sum[c] += p[c];
                            }
                        uint8_t* o = img + 54 + (size_t)(h - 1 - y) * stride + (size_t)x * 3;
                        int kk = k * k;
                        o[0] = (uint8_t)(sum[rgb ? 2 : 0] / kk); o[1] = (uint8_t)(sum[1] / kk); o[2] = (uint8_t)(sum[rgb ? 0 : 2] / kk);
                    }
                HANDLE f = CreateFileA(g_snapPath, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
                if (f != INVALID_HANDLE_VALUE)
                {
                    DWORD written = 0;
                    WriteFile(f, img, fileSize, &written, NULL);
                    CloseHandle(f);
                    LOG("lab: snapshot %s (%dx%d, format %d)", g_snapPath, w, h, (int)desc.Format);
                }
                free(img);
            }
            D3D12_RANGE none = {0, 0};
            readback->Unmap(0, &none);
        }
    }
    else LOG("lab: snapshot: could not make its D3D12 objects");
    if (fence) fence->Release();
    if (list) list->Release();
    if (alloc) alloc->Release();
    if (readback) readback->Release();
    if (ev) CloseHandle(ev);
    bb->Release();
    dev->Release();
}

static void GpuStart(); /* the GPU's load counter (below) */
static void OnPresent(IDXGISwapChain3* chain)
{
    NotePresent();
    g_chainSeen = chain;
    Render2TracePresent();
    GpuPresent();
    if (g_snapRequest && InterlockedExchange(&g_snapRequest, 0)) TakeSnapshot(chain);
    if (InterlockedExchange(&g_retry, 0)) { StopFrameThread(); DestroyAll(); InterlockedExchange(&g_failed, 0); LOG("starting VR again"); }
    if (g_failed) return;
    if (!g_gameWindow)
    {
        HWND window = NULL;
        IDXGISwapChain1* c1 = NULL;
        if (SUCCEEDED(chain->QueryInterface(__uuidof(IDXGISwapChain1), (void**)&c1)))
        {
            if (SUCCEEDED(c1->GetHwnd(&window))) g_gameWindow = window;
            c1->Release();
        }
    }
    if (!g_instance && (!LoadLoader() || !CreateInstance())) return;
    if (!g_system && !SystemFound()) return;
    if (!g_session)
    {
        if (!CreateSession(chain)) { DestroySession(); return; }
        InterlockedExchange(&g_off, XR_ON);
    }
    StartFrameThread();
    GpuStart();
    PresentFrame(chain);
}

/* ---------------------------------------------------------------------------------------------------------------- */
/* Game-thread API */

bool XrActive() { return g_active != 0 && g_lastDisplayTime != 0; }
void XrRequestRetry() { InterlockedExchange(&g_retry, 1); }
void XrSetPanelVisible(bool visible) { InterlockedExchange(&g_panelVisible, visible ? 1 : 0); }

void XrSetOverlay(int which, bool visible, const XrPosef& pose, float width)
{
    if (which < 0 || which >= OVL_COUNT) return;
    if (visible)
    {
        AcquireSRWLockExclusive(&g_poseLock);
        g_ovlPose[which] = pose;
        g_ovlWidth[which] = width;
        ReleaseSRWLockExclusive(&g_poseLock);
    }
    InterlockedExchange(&g_ovlVisible[which], visible ? 1 : 0);
}

void XrSetOverlayImage(int which, const uint32_t* rgba)
{
    if (which < 0 || which >= OVL_COUNT) return;
    size_t n = (size_t)kOverlayPx[which][0] * kOverlayPx[which][1];
    AcquireSRWLockExclusive(&g_panelLock);
    if (!g_ovlPixels[which]) g_ovlPixels[which] = (uint32_t*)malloc(n * 4);
    if (g_ovlPixels[which]) memcpy(g_ovlPixels[which], rgba, n * 4);
    ReleaseSRWLockExclusive(&g_panelLock);
    InterlockedExchange(&g_ovlDirty[which], 1);
}

void XrSetLaser(bool visible, V3 origin, V3 dir)
{
    if (visible)
    {
        AcquireSRWLockExclusive(&g_poseLock);
        g_laserOrigin = origin;
        g_laserDir = Norm(dir, {0, 0, -1});
        ReleaseSRWLockExclusive(&g_poseLock);
    }
    InterlockedExchange(&g_laserVisible, visible ? 1 : 0);
}

void XrSetPanelImage(const uint32_t* rgba, int width, int height)
{
    if (width != kPanelW || height != kPanelH) return;
    AcquireSRWLockExclusive(&g_panelLock);
    memcpy(g_panelPixels, rgba, sizeof g_panelPixels);
    ReleaseSRWLockExclusive(&g_panelLock);
    InterlockedExchange(&g_panelDirty, 1);
}

/* ---- the GPU's load (NVIDIA's counters: nvml.dll, part of the driver), for the log ----
 * A thread of its own samples it once a second (nvml's start can take a moment, which the game must not wait for): the
 * share of time the GPU was running work - anyone's: with Virtual Desktop its encoding is most of it (the 0.14 headset
 * session: 81-96% busy at any render size while the frame lock held), so it is no measure of the game's room. */
struct NvmlUtilization { unsigned int gpu, memory; };
static volatile LONG g_gpuSum, g_gpuCount, g_gpuState; /* state 0 not started, 1 sampling, 2 none */
static DWORD WINAPI GpuThread(void*)
{
    typedef int (*InitFn)(void);
    typedef int (*HandleFn)(unsigned int, void**);
    typedef int (*UtilFn)(void*, NvmlUtilization*);
    HMODULE m = LoadLibraryExW(L"nvml.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    InitFn init = m ? (InitFn)(void*)GetProcAddress(m, "nvmlInit_v2") : NULL;
    HandleFn handle = m ? (HandleFn)(void*)GetProcAddress(m, "nvmlDeviceGetHandleByIndex_v2") : NULL;
    UtilFn util = m ? (UtilFn)(void*)GetProcAddress(m, "nvmlDeviceGetUtilizationRates") : NULL;
    void* device = NULL;
    if (!init || !handle || !util || init() != 0 || handle(0, &device) != 0)
    {
        InterlockedExchange(&g_gpuState, 2);
        LOG("gpu: no NVIDIA counters (nvml.dll); the GPU's load is not logged");
        return 0;
    }
    InterlockedExchange(&g_gpuState, 1);
    for (;;)
    {
        NvmlUtilization u = {};
        if (util(device, &u) == 0 && u.gpu <= 100)
        {
            InterlockedExchangeAdd(&g_gpuSum, (LONG)u.gpu);
            InterlockedIncrement(&g_gpuCount);
        }
        Sleep(1000);
    }
}

static void GpuStats()
{
    if (g_gpuState == 0)
    {
        InterlockedExchange(&g_gpuState, 3);
        HANDLE t = CreateThread(NULL, 0, GpuThread, NULL, 0, NULL);
        if (t) { SetThreadPriority(t, THREAD_PRIORITY_LOWEST); CloseHandle(t); }
        return;
    }
    LONG n = InterlockedExchange(&g_gpuCount, 0), sum = InterlockedExchange(&g_gpuSum, 0);
    if (n > 0) LOG("gpu: busy %ld%% of the time on average (NVIDIA's counter, %ld samples)", sum / n, n);
}

static void GpuStart() { if (g_gpuState == 0) GpuStats(); }

void XrFrameStats()
{
    GpuStats();
    LONG64 period = g_lastPeriod;
    double fps = PresentRate();
    double ahead = g_predOffset >= 0 ? g_predOffset / 1e6 : -1;
    double spread = 0;
    if (g_predN > 1)
    {
        double m = g_predSum / g_predN;
        spread = sqrt(fmax(0.0, g_predSq / g_predN - m * m)) / 1e6;
    }
    double display = g_beatPeriod > 0 ? QpcMs(g_beatPeriod) : 0;
    LOG("xr: the headset wants a frame every %.1f ms (%.0f Hz; its display %.0f Hz); the game presents %.0f frames a second; poses "
        "predicted %.1f ms ahead (+- %.1f); %.0f%% of headset frames showed the previous image again",
        period / 1e6, period > 0 ? 1e9 / (double)period : 0.0, display > 0 ? 1000.0 / display : 0.0, fps, ahead, spread, FreeRepeatRate());
    PaceStats();
    StereoStats();
    EyesStats();
    g_predSum = g_predSq = 0;
    g_predN = 0;
}

void XrPushRenderPose(const XrPosef& pose, float verticalFov, bool cinema, const PushInfo& info)
{
    AcquireSRWLockExclusive(&g_ringLock);
    PoseEntry& e = g_fifo[g_fifoTail % 32];
    e.pose = pose;
    e.fov = verticalFov;
    e.zNear = info.zNear;
    e.zFar = info.zFar;
    e.eye = (int8_t)info.eye;
    e.spans = info.spans;
    memcpy(e.span, info.span, sizeof e.span);
    e.right = info.right; e.up = info.up; e.ahead = info.ahead; e.at = info.at;
    e.bodies = info.bodies;
    e.hudCam = info.hudCam; e.hudPose = info.hudPose; e.hudFov = info.hudFov; e.hudEye = (int8_t)info.hudEye; e.hudLop = info.hudLop; e.hudSpan = info.hudSpan;
    e.flags = (cinema ? (uint32_t)POSE_CINEMA : 0u) | (info.marked ? (uint32_t)POSE_MARKED : 0u) | (info.both ? (uint32_t)POSE_BOTH : 0u);
    e.serial = ++g_pushSerial;
    e.base = info.base;
    e.wake = g_wake;
    e.sealed = false;
    g_fifoTail++;
    if (g_fifoTail - g_fifoHead > 32) g_fifoHead = g_fifoTail - 32;
    ReleaseSRWLockExclusive(&g_ringLock);
}

void XrSealFrame(uint32_t hudParts)
{
    Placed p;
    PlacedNow(&p);
    p.hud = hudParts;
    AcquireSRWLockExclusive(&g_ringLock);
    for (uint32_t i = g_fifoHead; i != g_fifoTail; i++)
        if (g_fifo[i % 32].serial == g_pushSerial) { g_fifo[i % 32].placed = p; g_fifo[i % 32].sealed = true; }
    ReleaseSRWLockExclusive(&g_ringLock);
}

uint32_t XrNextPushSerial() { return g_pushSerial + 1; }
/* The render step's thread: when the game presents on it too (the lab: each frame presents the last one first), the
 * pacing waits right after the present - before the next frame's simulation and head pose, after the image is out -
 * instead of at the render step's end, where the wait held the finished image back a whole headset frame (lab: a
 * frame took 22.7 ms from its start to its present, locked at 45). */
static volatile DWORD g_stepThread, g_presentThread;
void XrNoteStepDone()
{
    InterlockedExchange(&g_stepDone, (LONG)g_pushSerial);
    Render2Note('E', g_pushSerial, 0, NULL);
    g_stepThread = GetCurrentThreadId();
}
bool XrPacesAtPresent() { return g_stepThread && g_stepThread == g_presentThread; }

void XrSetCinema(const XrPosef& pose, float width)
{
    AcquireSRWLockExclusive(&g_poseLock);
    g_cinemaPose = pose;
    g_cinemaWidth = width;
    ReleaseSRWLockExclusive(&g_poseLock);
}

void XrSetPanelPose(bool valid, const XrPosef& pose, float width)
{
    if (valid)
    {
        AcquireSRWLockExclusive(&g_poseLock);
        g_panelPose = pose;
        g_panelWidthM = width;
        ReleaseSRWLockExclusive(&g_poseLock);
    }
    InterlockedExchange(&g_panelPoseValid, valid ? 1 : 0);
}

HWND XrGameWindow() { return g_gameWindow; }

static float GetFloat(XrAction action, int hand)
{
    XrActionStateGetInfo info = {XR_TYPE_ACTION_STATE_GET_INFO};
    info.action = action;
    info.subactionPath = g_handPath[hand];
    XrActionStateFloat s = {XR_TYPE_ACTION_STATE_FLOAT};
    return XR_SUCCEEDED(p_xrGetActionStateFloat(g_session, &info, &s)) && s.isActive ? s.currentState : 0.0f;
}
static bool GetBool(XrAction action, int hand)
{
    XrActionStateGetInfo info = {XR_TYPE_ACTION_STATE_GET_INFO};
    info.action = action;
    info.subactionPath = g_handPath[hand];
    XrActionStateBoolean s = {XR_TYPE_ACTION_STATE_BOOLEAN};
    return XR_SUCCEEDED(p_xrGetActionStateBoolean(g_session, &info, &s)) && s.isActive && s.currentState;
}
static XrVector2f GetStick(int hand)
{
    XrActionStateGetInfo info = {XR_TYPE_ACTION_STATE_GET_INFO};
    info.action = a_stick;
    info.subactionPath = g_handPath[hand];
    XrActionStateVector2f s = {XR_TYPE_ACTION_STATE_VECTOR2F};
    return XR_SUCCEEDED(p_xrGetActionStateVector2f(g_session, &info, &s)) && s.isActive ? s.currentState : XrVector2f{0, 0};
}

bool XrSample(InputState* out)
{
    *out = InputState();
    if (!XrActive()) return false;
    AcquireSRWLockShared(&g_xrLock);
    bool ok = false;
    if (g_session)
    {
        XrTime base = PredictBase();
        XrTime when = base + PredictAhead();
        out->predBase = base;
        ok = LocateIn(g_view, when, &out->head);
        XrPosef floor;
        if (ok && g_floor && LocateIn(g_floor, when, &floor)) { out->floorKnown = true; out->floorY = floor.position.y; }
        if (ok)
        {
            XrViewLocateInfo li = {XR_TYPE_VIEW_LOCATE_INFO};
            li.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
            li.displayTime = when;
            li.space = g_local;
            XrViewState vs = {XR_TYPE_VIEW_STATE};
            XrView views[2] = {{XR_TYPE_VIEW}, {XR_TYPE_VIEW}};
            uint32_t n = 0;
            if (XR_SUCCEEDED(p_xrLocateViews(g_session, &li, &vs, 2, &n, views)) && n == 2 &&
                (vs.viewStateFlags & XR_VIEW_STATE_POSITION_VALID_BIT) && (vs.viewStateFlags & XR_VIEW_STATE_ORIENTATION_VALID_BIT))
            {
                for (int e = 0; e < 2; e++) { out->eye[e] = views[e].pose; out->eyeFov[e] = views[e].fov; }
                if (!g_viewsKnown)
                {
                    Q back = QConj(ToQ(out->head.orientation));
                    float turned[2];
                    for (int e = 0; e < 2; e++) { Q t = QMul(back, ToQ(views[e].pose.orientation)); turned[e] = 2 * asinf(Clampf(sqrtf(t.x * t.x + t.y * t.y + t.z * t.z), 0, 1)) / kDeg; }
                    LOG("OpenXR: the left eye's view %.1f .. %.1f deg across, %.1f .. %.1f up and down, turned %.1f deg; the right one's %.1f .. %.1f, %.1f .. %.1f, turned %.1f; %.1f mm apart",
                        (double)(views[0].fov.angleLeft / kDeg), (double)(views[0].fov.angleRight / kDeg), (double)(views[0].fov.angleDown / kDeg), (double)(views[0].fov.angleUp / kDeg), (double)turned[0],
                        (double)(views[1].fov.angleLeft / kDeg), (double)(views[1].fov.angleRight / kDeg), (double)(views[1].fov.angleDown / kDeg), (double)(views[1].fov.angleUp / kDeg), (double)turned[1],
                        (double)(Len(ToV(views[1].pose.position) - ToV(views[0].pose.position)) * 1000));
                }
                for (int e = 0; e < 2; e++) g_viewSpan[e] = {tanf(-views[e].fov.angleLeft), tanf(views[e].fov.angleRight), tanf(-views[e].fov.angleDown), tanf(views[e].fov.angleUp)};
                InterlockedExchange(&g_viewsKnown, 1);
                out->eyesValid = true;
                float ipd = Len(ToV(views[1].pose.position) - ToV(views[0].pose.position));
                if (ipd > 0.045f && ipd < 0.085f) InterlockedExchange(&g_eyeHalfMicrons, (LONG)(ipd * 0.5f * 1e6f));
            }
        }
        if (ok && g_actionsAttached)
        {
            XrActiveActionSet active = {g_set, XR_NULL_PATH};
            XrActionsSyncInfo sync = {XR_TYPE_ACTIONS_SYNC_INFO};
            sync.countActiveActionSets = 1;
            sync.activeActionSets = &active;
            if (XR_SUCCEEDED(p_xrSyncActions(g_session, &sync)))
                for (int h = 0; h < 2; h++)
                {
                    HandState& hs = out->hand[h];
                    hs.valid = LocateIn(g_gripSpace[h], when, &hs.grip, &hs.gripVelocity) && LocateIn(g_aimSpace[h], when, &hs.aim);
                    hs.trigger = GetFloat(a_trigger, h);
                    hs.squeeze = GetFloat(a_squeeze, h);
                    hs.stick = GetStick(h);
                    hs.stickClick = GetBool(a_stickClick, h);
                    hs.button1 = GetBool(a_button1, h);
                    hs.button2 = GetBool(a_button2, h);
                    hs.menu = h == 0 && GetBool(a_menu, h);
                }
        }
    }
    ReleaseSRWLockShared(&g_xrLock);
    out->valid = ok;
    return ok;
}

void XrHaptic(int hand, float amplitude, float seconds)
{
    hand = ArmOf(hand); /* (the controller in that hand) */
    if (!XrActive() || !g_actionsAttached) return;
    AcquireSRWLockShared(&g_xrLock);
    if (g_session)
    {
        XrHapticActionInfo info = {XR_TYPE_HAPTIC_ACTION_INFO};
        info.action = a_haptic;
        info.subactionPath = g_handPath[hand];
        XrHapticVibration v = {XR_TYPE_HAPTIC_VIBRATION};
        v.amplitude = amplitude;
        v.duration = (XrDuration)(seconds * 1e9);
        v.frequency = XR_FREQUENCY_UNSPECIFIED;
        p_xrApplyHapticFeedback(g_session, &info, (const XrHapticBaseHeader*)&v);
    }
    ReleaseSRWLockShared(&g_xrLock);
}

/* ---------------------------------------------------------------------------------------------------------------- */
/* Present hooks */

typedef HRESULT(STDMETHODCALLTYPE* PresentFn)(IDXGISwapChain3*, UINT, UINT);
typedef HRESULT(STDMETHODCALLTYPE* Present1Fn)(IDXGISwapChain3*, UINT, UINT, const DXGI_PRESENT_PARAMETERS*);
static PresentFn g_present;
static Present1Fn g_present1;
static thread_local int t_depth;

/* after the game's present: the pacing, when the render step's thread presents (above) */
static void AfterPresent()
{
    DWORD me = GetCurrentThreadId();
    if (g_presentThread != me)
    {
        g_presentThread = me;
        static int logged;
        if (logged++ < 3)
            LOG("pacing: the game presents on thread %lu, its render steps run on %lu: the frame lock waits %s", me, g_stepThread,
                me == g_stepThread ? "right after each present" : "after each render step");
    }
    if (XrPacesAtPresent()) XrPaceGame();
}

static HRESULT STDMETHODCALLTYPE PresentDetour(IDXGISwapChain3* chain, UINT interval, UINT flags)
{
    bool outer = t_depth++ == 0 && !(flags & DXGI_PRESENT_TEST);
    if (outer) { OnPresent(chain); EyesPresented(); }
    HRESULT hr = g_present(chain, interval, flags);
    if (outer) AfterPresent();
    t_depth--;
    return hr;
}

static HRESULT STDMETHODCALLTYPE Present1Detour(IDXGISwapChain3* chain, UINT interval, UINT flags, const DXGI_PRESENT_PARAMETERS* params)
{
    bool outer = t_depth++ == 0 && !(flags & DXGI_PRESENT_TEST);
    if (outer) { OnPresent(chain); EyesPresented(); }
    HRESULT hr = g_present1(chain, interval, flags, params);
    if (outer) AfterPresent();
    t_depth--;
    return hr;
}

/* ---- when an overlay takes the game's Present over ----
 * Two testers' games ran flat, the mod's Present never called: RivaTuner Statistics Server (RTSSHooks64.dll) hooked the game's
 * Present1 after HellForge, over its hooks, and calls on to the game's own code past them (HellForge's editor saw it, "another
 * overlay hooked its code over the editor's", and put itself in front again; the mod did not). So: the game thread running
 * 5 s with no frame through the mod, the mod follows the jump that now starts Present / Present1 - into an overlay's own
 * code - and hooks there too (HellForge chains it behind whoever is there; t_depth keeps one frame from counting twice).
 * Still nothing: the monitor names the overlays it found. */
static PresentFn g_presentB;
static Present1Fn g_present1B;
static uintptr_t g_presentAt, g_present1At;
static HRESULT STDMETHODCALLTYPE PresentDetourB(IDXGISwapChain3* chain, UINT interval, UINT flags)
{
    bool outer = t_depth++ == 0 && !(flags & DXGI_PRESENT_TEST);
    if (outer) { OnPresent(chain); EyesPresented(); }
    HRESULT hr = g_presentB(chain, interval, flags);
    if (outer) AfterPresent();
    t_depth--;
    return hr;
}
static HRESULT STDMETHODCALLTYPE Present1DetourB(IDXGISwapChain3* chain, UINT interval, UINT flags, const DXGI_PRESENT_PARAMETERS* params)
{
    bool outer = t_depth++ == 0 && !(flags & DXGI_PRESENT_TEST);
    if (outer) { OnPresent(chain); EyesPresented(); }
    HRESULT hr = g_present1B(chain, interval, flags, params);
    if (outer) AfterPresent();
    t_depth--;
    return hr;
}
/* where the code at a function's start jumps (0: no jump there) */
static uintptr_t JumpTarget(uintptr_t at)
{
    uint8_t b[16] = {};
    if (!at || g_hf->read(at, b, sizeof b)) return 0;
    if (b[0] == 0xE9) { int32_t rel; memcpy(&rel, b + 1, 4); return at + 5 + (intptr_t)rel; }
    if (b[0] == 0xFF && b[1] == 0x25) { int32_t rel; memcpy(&rel, b + 2, 4); uintptr_t slot = at + 6 + (intptr_t)rel, to = 0; return g_hf->read(slot, &to, 8) ? 0 : to; }
    if (b[0] == 0x48 && b[1] == 0xB8 && b[10] == 0xFF && b[11] == 0xE0) { uintptr_t to; memcpy(&to, b + 2, 8); return to; }
    return 0;
}
static const char* const kOverlays[][2] = {
    {"RTSSHooks64.dll", "RivaTuner Statistics Server (MSI Afterburner)"}, {"DiscordHook64.dll", "Discord's overlay"},
    {"graphics-hook64.dll", "OBS (game capture)"}, {"SpecialK64.dll", "Special K"}, {"ReShade64.dll", "ReShade"},
    {"OverlayHook64.dll", "an overlay (OverlayHook64)"}, {"gameoverlayrenderer64.dll", "Steam's overlay"}, {"nvspcap64.dll", "NVIDIA's overlay"},
};
/* the overlays loaded in the game (the first ones named first: the likely culprits) */
static void OverlaysLoaded(char* out, size_t n)
{
    out[0] = 0;
    size_t k = 0;
    for (auto& o : kOverlays)
        if (GetModuleHandleA(o[0]) && k + strlen(o[1]) + 3 < n) k += (size_t)snprintf(out + k, n - k, "%s%s", k ? ", " : "", o[1]);
}
static bool Follow(uintptr_t at, void* detour, void** original, const char* name)
{
    uintptr_t to = JumpTarget(at);
    if (!to) { LOG("frames: %s starts with no jump: nothing to follow", name); return false; }
    MEMORY_BASIC_INFORMATION mbi = {};
    HMODULE module = NULL;
    char file[MAX_PATH] = "";
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)to, &module) && module)
        GetModuleFileNameA(module, file, sizeof file);
    VirtualQuery((void*)to, &mbi, sizeof mbi);
    const char* base = strrchr(file, '\\') ? strrchr(file, '\\') + 1 : file;
    bool overlay = false;
    for (auto& o : kOverlays) overlay |= _stricmp(base, o[0]) == 0;
    /* an overlay's own code, or a block it made for its jump (HellForge's own hooks jump into a block of theirs, not to its start) */
    bool ok = overlay || (!module && mbi.Type == MEM_PRIVATE && (uintptr_t)mbi.AllocationBase == to);
    LOG("frames: %s jumps to %p (%s): %s", name, (void*)to, *base ? base : "memory no module owns", ok ? "followed" : "not followed (not an overlay's)");
    if (!ok) return false;
    if (g_hf->hook_ex(g_mod, to, detour, original, -10)) { LOG("frames: hooking %s's new start failed", name); return false; }
    return true;
}
void XrPresentWatch(double now)
{
    static double since = -1, followedAt = -1;
    static bool told;
    if (g_lastPresentQpc && QpcMs(Qpc() - g_lastPresentQpc) < 3000) { since = -1; if (g_noFrames) { InterlockedExchange(&g_noFrames, 0); LOG("frames: the game's frames reach the mod now"); } return; }
    if (!g_presentAt || LabActive()) return;
    if (since < 0) { since = now; return; }
    if (now - since < 5) return;
    if (followedAt < 0)
    {
        followedAt = now;
        char who[160];
        OverlaysLoaded(who, sizeof who);
        LOG("frames: the game runs, but none of its frames reached the mod in 5 s - an overlay over the game's Present? Loaded: %s", *who ? who : "none known");
        bool a = Follow(g_presentAt, (void*)PresentDetourB, (void**)&g_presentB, "Present");
        bool b = Follow(g_present1At, (void*)Present1DetourB, (void**)&g_present1B, "Present1");
        if (!a && !b) followedAt = now - 10; /* (nothing to wait for) */
        return;
    }
    if (now - followedAt < 4 || told) return;
    told = true;
    char who[160];
    OverlaysLoaded(who, sizeof who);
    snprintf(g_noFramesWho, sizeof g_noFramesWho, "In the game: %s.", *who ? who : "no overlay the mod knows");
    InterlockedExchange(&g_noFrames, 1);
    LOG("frames: still none: the monitor names the overlays (%s)", g_noFramesWho);
}

static bool ProbeSwapChain(void** present, void** present1)
{
    HMODULE d3d12 = LoadLibraryW(L"d3d12.dll"), dxgi = LoadLibraryW(L"dxgi.dll");
    typedef HRESULT(WINAPI * CreateDeviceFn)(IUnknown*, D3D_FEATURE_LEVEL, REFIID, void**);
    typedef HRESULT(WINAPI * CreateFactoryFn)(REFIID, void**);
    auto createDevice = d3d12 ? (CreateDeviceFn)(void*)GetProcAddress(d3d12, "D3D12CreateDevice") : NULL;
    auto createFactory = dxgi ? (CreateFactoryFn)(void*)GetProcAddress(dxgi, "CreateDXGIFactory1") : NULL;
    if (!createDevice || !createFactory) return false;

    WNDCLASSEXW type = {sizeof type, 0, DefWindowProcW, 0, 0, GetModuleHandleW(NULL), NULL, NULL, NULL, NULL, L"Hd2VrProbe", NULL};
    RegisterClassExW(&type);
    HWND window = CreateWindowExW(0, type.lpszClassName, L"", WS_OVERLAPPEDWINDOW, 0, 0, 64, 64, NULL, NULL, type.hInstance, NULL);
    ID3D12Device* device = NULL;
    ID3D12CommandQueue* queue = NULL;
    IDXGIFactory2* factory = NULL;
    IDXGISwapChain1* swapChain = NULL;
    bool found = false;
    D3D12_COMMAND_QUEUE_DESC queueDesc = {D3D12_COMMAND_LIST_TYPE_DIRECT, 0, D3D12_COMMAND_QUEUE_FLAG_NONE, 0};
    DXGI_SWAP_CHAIN_DESC1 desc = {};
    desc.Width = desc.Height = 64;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    if (window && SUCCEEDED(createDevice(NULL, D3D_FEATURE_LEVEL_11_0, __uuidof(ID3D12Device), (void**)&device)) &&
        SUCCEEDED(device->CreateCommandQueue(&queueDesc, __uuidof(ID3D12CommandQueue), (void**)&queue)) &&
        SUCCEEDED(createFactory(__uuidof(IDXGIFactory2), (void**)&factory)) &&
        SUCCEEDED(factory->CreateSwapChainForHwnd(queue, window, &desc, NULL, NULL, &swapChain)))
    {
        void** table = *(void***)swapChain;
        *present = table[8];
        *present1 = table[22];
        IDXGISwapChain3* chain3 = NULL;
        if (SUCCEEDED(swapChain->QueryInterface(__uuidof(IDXGISwapChain3), (void**)&chain3)))
        {
            for (size_t at = sizeof(void*); at < 0x2000 && g_queueOffset == 0; at += sizeof(void*))
            {
                void* value = NULL;
                if (g_hf->read((uintptr_t)chain3 + at, &value, sizeof value)) break;
                if (value == (void*)queue) g_queueOffset = at;
            }
            chain3->Release();
        }
        found = true;
    }
    if (swapChain) swapChain->Release();
    if (factory) factory->Release();
    if (queue) queue->Release();
    if (device) device->Release();
    if (window) DestroyWindow(window);
    UnregisterClassW(type.lpszClassName, type.hInstance);
    return found;
}

bool XrInstallHooks(HfMod* mod)
{
    void *present = NULL, *present1 = NULL;
    if (!ProbeSwapChain(&present, &present1)) { LOG("VR off: no D3D12 probe swap chain"); return false; }
    LOG("a swap chain keeps its queue at +0x%x", (unsigned)g_queueOffset);
    if (g_hf->hook_ex(mod, (uintptr_t)present, (void*)PresentDetour, (void**)&g_present, -10) ||
        g_hf->hook_ex(mod, (uintptr_t)present1, (void*)Present1Detour, (void**)&g_present1, -10))
    { LOG("VR off: could not hook Present"); return false; }
    g_presentAt = (uintptr_t)present;
    g_present1At = (uintptr_t)present1;
    LOG("hooked Present and Present1; VR starts with the first frame");
    return true;
}
