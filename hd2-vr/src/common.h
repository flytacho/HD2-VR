/* HD2 VR: shared declarations between the modules.
 *
 *   main.cpp     init, settings, events, the engine hooks (render step, scene update, world-from-local)
 *   xr.cpp       OpenXR: instance, session, actions; the frame thread that feeds the headset; the game's pacing; quads
 *   game.cpp     Tick(): world mapping, first-person camera, body yaw control, locomotion, buttons, zones, throws
 *   body.cpp     the local Helldiver's unit and skeleton: torso, arm IK, the pointing hand, head hiding
 *   weapons.cpp  shots from the controller (RealizePellet)
 *   input.cpp    keyboard and mouse emulation (SendInput) into the game; keeping the game's window in front
 *   pad.cpp      a virtual gamepad (XInput) for the game's menus
 *   panel.cpp    the arm pad: the mission's map (the level generator's data), a radar, the frame rate (CPU raster)
 *   strat.cpp    stratagems: the arm keypad, the hologram of codes, the ball in the left hand
 *   graphics.cpp the graphics levels: each eye's size, the game's display settings (F3); lua.cpp, the game's own Lua
 *   options.cpp  VR settings in the game's own menu, and what the F keys switch
 *   hud.cpp      the game's HUD taken off the picture: a visor, or the forearm (F1); the counter on the gun
 *   notice.cpp   a short notice in the headset; font.cpp, the mod's lettering; pictures.cpp, pictures for a report (F12)
 *   eyes.cpp     both eyes drawn by the game: a second camera, each eye's DLSS, the game's composite drawn again
 *   stereo.cpp   each eye's picture from the game's one and its depth buffer (taken where DLSS gets it)
 *   rate.cpp     fixed foveated rendering: the picture's edges shaded coarser (variable rate shading)
 *   render2.cpp  how the engine renders (research tools, lab)
 *   lab.cpp      development without a headset (lab.ini): commands; xrfake.cpp, the stand-in OpenXR runtime */
#pragma once
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <math.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stddef.h>

#define XR_NO_PROTOTYPES
#define XR_USE_PLATFORM_WIN32
#define XR_USE_GRAPHICS_API_D3D12
#include "openxr/openxr.h"
#include "openxr/openxr_platform.h"

#include "hellforge_mod.h"
#include "hellforge_functions.h"
#include "hellforge_globals.h"

#include "vrmath.h"

#define HD2VR_VERSION "0.44.0"
enum { GRAPHICS_AUTO = -2, GRAPHICS_CUSTOM = -1 }; /* auto: by the graphics card, once it is known */

extern const HfApi* g_hf;
extern HfMod* g_mod;
#define LOG(...) g_hf->log(g_mod, __VA_ARGS__)

/* ---- settings (hd2vr.ini) ---- */
/* a key of the game's: what the mod sends, and how the game wants it pressed (binds.cpp) */
#define KEY_SCAN 0x8000                  /* the code is a scan code: a place on the keyboard, whatever its layout */
#define KEY_EXT 0x4000
enum { HOW_PRESS, HOW_HOLD, HOW_TAP, HOW_DOUBLE, HOW_LONG };
struct Key { WORD code = 0; uint8_t how = HOW_PRESS; WORD pad = 0; uint8_t padHow = HOW_PRESS; };

struct Settings
{
    /* view */
    int cameraOverride = 1;
    int firstPerson = 1;
    int usePosition = 1;
    float positionScale = 1.0f;
    float verticalFovDeg = 55.0f;
    int frameLock = 1;                         /* the game renders one frame per headset frame (or every second one), evenly */
    float maxFps = 0;                          /* unlocked (F5, or the game too slow for the lock): the cap, 0 none */
    int stereo = 1;                            /* 1: both eyes drawn by the game (eyes.cpp); 2: each eye's picture from the game's one and its depth (stereo.cpp);
                                                * 3: the eyes drawn by turns, the other made from it and its own last picture (stereo.cpp); 0 mono */
    int trimViews = 0;                         /* 3D: each eye drawn as far as it sees to each side, not as far as the furthest side (its own off-centre
                                                * view). Off since 0.39.1: the game then lights its fog and sky for a centred view - each eye's own wrong */
    int foveation = 0;                         /* rate.cpp: 0 off, 1 light, 2 medium, 3 strong (FOVEA_COUNT) */
    int frameGen = 2;                          /* FRAMEGEN_*: each picture sent once, for a frame generator between the mod and the headset */
    int fastAim = 3;                           /* (stereo=3) aiming down a sight: 3 both eyes drawn, 0 by turns as ever (game.cpp g_aimPolicy) */
    int cropViews = 2;                         /* the part of each picture its eye sees sent, not all of it: 0 never, 1 always, 2 where the runtime needs it (Meta's) */
    float stereoStrength = 1.0f;               /* x your eyes' real distance: 1 true size, less flatter */
    float stereoNearM = 0.2f;                  /* things nearer than this shift as if this near (metres) */
    int bodyFollowsView = 1;                   /* hold the aim key so the Helldiver faces where you look */
    int steerPitch = 1, invertPitch = 0;
    int cinemaAuto = 1;                        /* menus show as a flat screen */
    int menuVr = 1;                            /* ... which stands in the ship (or the mission) around you; 2: the game's own menu too; 0: in the dark */
    /* the HUD */
    int hud = 0;                               /* HUD_VISOR, HUD_ARM, HUD_GAME */
    float hudSize = 1, hudDistance = 1.1f, hudSpread = 1; /* the visor: x the size, metres away, x how far from the middle */
    int gunCounter = 1;                        /* the rounds shown on the gun */
    int pictures = 0;                          /* pictures.cpp: also by itself */
    int drop3d = 1;                            /* the drop (destroyer, hellpod's fall) in VR from the game's camera */
    int aimWithView = 1;                       /* the game's camera (its markers) follows your view until you shoot (0: the gun's, always) */
    int down3d = 1;
    int blindSurfaces = 0;                     /* experimental: black when the game's depth says the eye went through a surface */
    int scenes360 = 1;                         /* scenes of the game's own camera (the jump, the launch, the glide, the extraction) around you, not flat */                            /* the time down after a death in VR from the game's camera too (0: the flat screen) */
    float cinemaWidth = 2.8f, cinemaDistance = 2.0f;
    int graphics = GRAPHICS_AUTO;              /* graphics.cpp: 0 low, 1 medium, 2 high, 3 ultra; GRAPHICS_CUSTOM: the game's own settings, window_width */
    int upscaler = 0;                          /* graphics.cpp (0.44): 0 auto (DLSS on an NVIDIA RTX card, FSR on any other), 1 DLSS, 2 FSR */
    int windowWidth = 0, windowHeight = 0;     /* the VR window's size (each eye's picture); 0: native (the headset's pixels) */
    int nativeMax = 2560;                      /* native: at most this */
    int autoSize = 0;                          /* the frame lock not holding in play: a graphics level down */
    int twoHanded = 1;
    float meleeSpeed = 3.0f;                   /* m/s: a hand struck out forwards this fast is a melee */
    int meleeContact = 1;                      /* melee.cpp: a blow hits what the blade, the gun or the fist meets; 0: the game's own attack, pressed at a swing */
    bool triggerMap = false;                    /* the left trigger held: the map before you, as up to 0.41 (else the wheel of commands) */
    bool gunMirror = true;                     /* left-handed: the gun itself mirrored */
    int gunHand = 0;                           /* GUN HAND: 0 right, 1 left (experimental: everything the hands do mirrored, the sticks as ever), 2 left, the sticks too */
    int weaponWeight = 1;                      /* WEAPON WEIGHT: 0 none, 1 light, 2 real - the gun comes after the hand as its ergonomics say */
    bool reloadByHand = false;                 /* RELOAD (0.44): a magazine taken at the hip and pushed into the gun (game.cpp) */
    int physicalCrouch = 1;                    /* crouching for real crouches the Helldiver */
    float physicalCrouchM = 0.35f;             /* how far the head must drop below its recentered height */
    int vignette = 1;                          /* darken the view's edges while moving or turning smoothly */
    int controlFov = 1;                        /* set the game camera's field of view to the headset's */
    float fovMarginDeg = 4;                    /* extra degrees around the headset's view (head turns between frames) */
    float nearClip = 0.04f;                    /* first person: the camera's near plane, metres */
    int mouseDelayFrames = 3;                  /* frames before the game's camera shows a mouse move */
    float eyeForward = 0.10f, eyeUp = 0.05f;   /* metres from the head bone, first person */
    float eyeLift = 0;                         /* HEIGHT: he is this much taller than the game has him (metres), and your eye with him */
    int heightAuto = 0;                        /* HEIGHT automatic: as tall as you, by your headset over your room's floor */
    float mountedUp = 0.4f;                    /* at a gun that stands by itself: the eye this far over the gunner's head */
    float mechUp = 0.75f;                      /* in a mech: over the pilot's, out of the roof */
    float carUp = 0.0f;                        /* in a car: over the head bone */
    int vehicleSeat = 0;                       /* cars and mechs: 0 from behind, 1 from the seat */
    float worldScale = 1.0f;                   /* how big the world feels: the eyes' distance and the head's moves divided by it */
    float headSmoothing = 0.15f;               /* 0..1 per frame: how fast the eye follows the head bone */
    int hideHead = 1;
    int hideBack = 1;                          /* GUNS ON YOUR BACK: a gun put away on the back or hip is not drawn (it crossed the view as the head turned) */
    int handsOnly = 0;                         /* YOUR BODY: 1 nothing of the Helldiver drawn but his hands and what they hold (carry.cpp) */
    int torsoFollow = 1;                       /* first person: the upper body stands under the head and faces its way */
    int skipTitle = 1;                         /* the title screen's "press any key" pressed by itself */
    /* body control */
    float aimLead = 1.0f;                      /* how far the steering leads a gun being turned (1: all of the game's delay) */
    int driveGameCamera = 1;                   /* steer the game's camera (aim, facing) after the head with mouse input */
    float mouseGain = 0.35f;
    float mouseDegPerCount = 0.05f;            /* first guess; learnt while playing */
    int walkDirection = 0;                     /* the left stick walks: WALK_* */
    int run = 0;                               /* RUN_CLICK: a click of the left stick runs; RUN_ALWAYS: the stick pushed far runs, a click walks */
    int walkStick = 1;                         /* ... through the virtual pad's stick (any direction, any speed); 0: W A S D (eight directions) */
    int turnMode = 0;                          /* 0 snap, 1 smooth */
    float snapDeg = 30, smoothDegPerSec = 120;
    /* hands */
    int armIk = 1;
    float weaponPitchDeg = 0;                  /* tilt of the weapon against the controller's pointing ray */
    float meleeTilt = 0;                       /* a melee weapon's head forward of the controller's handle, degrees */
    char weaponTilt[256] = "";                 /* "CQC-19=20, P-4=-5": single weapons' own, on top */
    float supportRollDeg = 70;                 /* both hands on the gun: the left palm turned up under it (0: as on a foregrip) */
    int aimFromController = 1;                 /* shots leave from the right controller's ray */
    int laser = 1;                             /* LASER_*: the gun's laser sight */
    int flashlight = 1;                        /* the guns' flashlights: 1 automatic, as the game has them, 0 off */
    float throwMinSpeed = 2.5f;                /* a throw this fast (m/s) goes where the hand threw it; slower, where you look */
    int leftHandThrows = 1;                    /* grenades held with X and stratagem balls sit in the left hand */
    float grenadeHoldS = 0.18f;                /* X held this long: the grenade goes to the left hand (shorter: a quick throw) */
    int reachUse = 1;                          /* the free hand stretched out and closed uses what it reaches for, as Y does */
    float stimHoldS = 0.3f;                    /* Y held this long: a stim in the left hand, used against the body */
    int stickArrows = 1;                       /* stratagem menu: right stick flicks enter arrows too */
    int stratagemWalk = 1;                     /* stratagem menu: the left stick still walks (through the virtual pad) */
    int arrowHints = 1;                        /* stratagem keypad: the keys that continue a code glow */
    /* menus */
    int menuInput = 0;                         /* 0 auto (gamepad when the game reads XInput, else stick mouse), 1 gamepad, 2 stick mouse */
    int keepFocus = 1;                         /* bring the game's window back to the front when a controller is used */
    /* panel */
    int panel = 1;
    float panelWidth = 0.15f;                  /* the arm pad, metres across (the radar) */
    float radarRange = 40;
    float keypadSize = 0.17f;                  /* the stratagem keypad on the arm, metres across */
    int padMap = 1;                            /* in missions the arm pad shows the mission's map */
    float padMapWidth = 0.175f;                /* the arm pad while it shows the map, metres along the forearm */
    float frontMapWidth = 0.55f;               /* the left trigger held: the map in front of you, metres across */
    /* keys the game is bound to (names: a-z, 0-9, space, tab, escape, enter, left shift, left ctrl, left alt, up, down,
     * left, right, f1-f12, mouse1-mouse5) */
    Key keyForward, keyBack, keyLeft, keyRight, keySprint, keyDive, keyClimb, keyCrouch, keyReload, keyInteract, keyStim, keyMelee, keyFire, keyAim, keyGrenade, keyPrimary, keySecondary,
        keySupport, keyPing, keyStratagem, keyUp, keyDown, keyArrowLeft, keyArrowRight, keyMenu; /* the player's own (binds.cpp) */
};
extern Settings g_cfg;
/* Left-handed (0.42): the controllers trade places where they are read (game.cpp Sample). Everywhere else "right", hand 1, is the hand with the gun and
 * "left", hand 0, the other one. Only the Helldiver's own arms are still his right and left: */
static inline bool Lefty() { return g_cfg.gunHand != 0; }
static inline int ArmOf(int hand) { return Lefty() ? 1 - hand : hand; } /* his arm for that hand */
extern wchar_t g_modDir[MAX_PATH];
void LoadSettings();

/* ---- controller and head state, sampled on the game thread each frame ---- */
struct HandState
{
    bool valid = false;
    XrPosef grip{}, aim{};
    V3 gripVelocity{};          /* local space, m/s */
    float trigger = 0, squeeze = 0;
    XrVector2f stick{};
    bool stickClick = false;
    bool button1 = false, button2 = false;  /* A/B on the right hand, X/Y on the left */
    bool menu = false;                      /* left only */
};
struct InputState
{
    bool valid = false;
    XrPosef head{};
    bool eyesValid = false;
    XrPosef eye[2]{};           /* the eyes (local space) */
    XrFovf eyeFov[2]{};
    HandState hand[2];          /* 0 left, 1 right */
    int64_t predBase = 0;       /* the runtime time the sample's prediction was measured from */
    bool floorKnown = false;    /* the room's floor, its height in local space */
    float floorY = 0;
};

/* ---- xr.cpp ---- */
bool XrInstallHooks(HfMod* mod);         /* Present / Present1; VR starts with the first frame */
bool XrActive();                         /* frames go to a visible session */
bool XrSample(InputState* out);          /* sync actions, locate the head and hands at the predicted display time */
/* The pose a render step renders with (the head), the vertical field of view (radians) the game camera has; cinema: the
 * frame shows as a flat screen (menus). zNear / zFar: the game camera's planes (0: unknown), for reading its depth.
 * both: drawn twice - for both eyes, the VR camera at the left one; or (cinema) the game's own view for the flat screen, and
 * the world around it from the head, fov that one's. */
/* What is close at hand and moves with you: the gun, each hand, forearm and upper arm, the chest. Each is taken as one stiff thing - its place
 * and axes as drawn this frame (world) - that fills a line of some thickness. The mod sets them itself, so how they moved from one picture
 * to another is known exactly: fast 3D's two passes use it (stereo.cpp), where the engine's motion vectors only tell the last frame's. */
enum { NEAR_GUN, NEAR_RHAND, NEAR_RFOREARM, NEAR_RUPPER, NEAR_LHAND, NEAR_LFOREARM, NEAR_LUPPER, NEAR_CHEST, NEAR_COUNT };
struct NearBody { uint32_t id = 0; V3 at{}; M3 rot{}; V3 a{}, b{}; float r = 0; }; /* id: 0 none; another id is another thing */
struct NearBodies { NearBody of[NEAR_COUNT]; };
void BodyNear(NearBodies* out);          /* body.cpp: as drawn this frame (after the scene update) */
struct PushInfo
{
    NearBodies bodies;
    int64_t base = 0;
    bool marked = false, both = false;
    float zNear = 0, zFar = 0;
    int eye = -1;               /* drawn for one eye alone (by turns): 0 left, 1 right; -1 from the middle, or both */
    bool spans = false;         /* the pictures' own reach (else symmetric, by the field of view): the left eye's, the right one's - */
    Span span[2];               /* ... of a menu's frame the world around it, in the first */
    V3 right{}, up{}, ahead{}, at{}; /* the head in the game's world: its axes, its place (stereo=3: each eye's last picture looked into from here) */
    /* the game's camera as it placed its HUD's markers for this frame - during its update, so where the last render step had put it */
    bool hudCam = false;
    XrPosef hudPose{};          /* ... in the headset's space */
    float hudFov = 0;           /* ... its own field of view (vertical, radians; symmetric) */
    int hudEye = -1;            /* ... at an eye's place, by turns: 0 left, 1 right; -1 the middle, or both eyes drawn */
    bool hudLop = false;        /* ... its object held that eye's own reach (lopkeep): */
    Span hudSpan{};
};
void XrPushRenderPose(const XrPosef& pose, float verticalFov, bool cinema, const PushInfo& info);
uint32_t XrNextPushSerial();             /* the serial the next push gets */
void XrSealFrame(uint32_t hudParts);     /* the step's last word on what shows with its picture: the overlays as set now, the HUD's parts */
void XrNoteStepDone();                   /* main.cpp: a render step finished (its frame went to the renderer) */
void XrPaceGame();                       /* waits until the game's next frame is due (frame_lock) */
bool XrPacesAtPresent();                 /* the wait runs after the game's present (it presents on the render step's thread) */
const char* XrPaceStatus();              /* "45 LOCK", "62 FREE": the frame rate and pacing, for the arm pad */
void XrMarkTest(int presents, const char* csvPath); /* lab: which frame each present shows */
bool XrMarkTestActive();
void XrSetCinema(const XrPosef& pose, float width);   /* where the flat screen stands (local space) */
/* The arm pad's quad (local space) and its width in metres; invalid: on the left controller. */
void XrSetPanelPose(bool valid, const XrPosef& pose, float width);
HWND XrGameWindow();
void XrHaptic(int hand, float amplitude, float seconds);
void XrRequestRetry();
/* why VR is not on; what: the failing step, for XR_OFF_FAILED */
enum { XR_ON, XR_OFF_STARTING, XR_OFF_HEADSET, XR_OFF_RUNTIME, XR_OFF_GPU, XR_OFF_ENDED, XR_OFF_FAILED, XR_OFF_NOFRAMES };
void StereoProbeSet(bool want, float zNear, float zFar); /* stereo.cpp: the surface probe at each DLSS run (the camera's planes) */
bool StereoProbeRead(float* cover, float* veryNear, float* nearest); /* a new probe: the share of the view's middle within 9 / 5 cm, the nearest */
void XrHideScreen(bool hide);      /* the menus' flat screen not shown (a scene is around you) */
void XrKeepAround(bool keep);      /* the last picture of a scene kept around you (the worlds swap meanwhile) */
uintptr_t EyesSceneCamera(float pose[16], bool* mainViewport, void** world); /* eyes.cpp: a camera of the game's own drawing the main view lately (0 none), its pose and world */
void EyesSceneUsed(const float pose[16]); /* ... the one this frame's eye is placed by (the log tells how far off it came out) */
bool CameraWorldPose(uintptr_t camera, float m[16]); /* eyes.cpp: a camera object's node's world matrix now (rows right, forward, up, place) */
void EyesSceneWant(bool want, uintptr_t camera); /* ... the second camera drawn with that camera's calls (a scene around you) */
void XrSetBlind(float amount);    /* 0 .. 1: black over the view (the eye under the feet, or leaned on into a wall) */
void XrPresentWatch(double now);  /* the game thread, each frame: no frame reaches the mod (an overlay took the game's Present over)? */
int XrOff(const char** what);
/* What the frame thread shows besides the game's frame. */
void XrSetPanelImage(const uint32_t* rgba, int width, int height); /* copied; shown while the panel is up */
void XrSetPanelVisible(bool visible);
void XrSetLaser(bool visible, V3 origin = {0, 0, 0}, V3 dir = {0, 0, -1}); /* local space ray */
/* Extra quads (local space): the stratagem keypad, the hologram of codes, the stim, the fingertip's dot and the pointer
 * that reaches it from the right controller. Images are copied; size in metres. */
enum { OVL_GUN, OVL_KEYPAD, OVL_HOLOGRAM, OVL_STIM, OVL_TIP, OVL_POINTER, OVL_CARD, OVL_FRAME, OVL_TAB, OVL_OPTIONS, OVL_DOT, OVL_NOTICE, OVL_SWITCH, OVL_COUNT }; /* (drawn in this order) */
static constexpr int kOverlayPx[OVL_COUNT][2] = {{256, 168}, {384, 384}, {512, 384}, {64, 160}, {32, 32}, {16, 128}, {384, 192}, {384, 400}, {384, 108}, {1920, 1080}, {32, 32}, {448, 88}, {384, 384}};
void XrSetOverlay(int which, bool visible, const XrPosef& pose, float width);
void XrSetOverlayImage(int which, const uint32_t* rgba);
void XrRequestSnapshot(const char* path, bool full = false); /* the next presented frame as a BMP */
bool XrSnapshotPending();
void XrSetVignette(bool on);             /* darken the view's edges */
bool XrShowsStereo();                    /* the last frame went to the eyes as two pictures */
enum { FRAMEGEN_OFF, FRAMEGEN_ON, FRAMEGEN_AUTO };
int XrFramesPerShown();                  /* the game's frames for each one the headset is shown (1 mostly) */
bool XrFrameGenOn();                     /* each of the game's pictures goes to the headset's software once (frame_generation) */
const char* XrFrameGenName();            /* the frame generator found among the OpenXR layers ("": none) */
void XrFrameStats();                     /* the frame loop's numbers, to the log */
uint32_t XrRecommendedWidth();           /* the runtime's own eye size (0 unknown) */
uint32_t XrRecommendedHeight();
void XrFrameSize(int* w, int* h);        /* the size the game's frames come in (0 before the first) */
bool XrPaceHolding();                   /* the frame lock holds the game to the headset (not unlocked) */
float XrPaceTarget();                    /* the frame rate the lock aims at (45 at 90 Hz); 0 unknown */
float XrGameRate();                      /* the game's frame rate now (presents a second, smoothed) */

/* A transition barrier for D3D12 command lists. */
static inline void Barrier(ID3D12Resource* resource, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to, D3D12_RESOURCE_BARRIER* out)
{
    *out = {};
    out->Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    out->Transition.pResource = resource;
    out->Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    out->Transition.StateBefore = from;
    out->Transition.StateAfter = to;
}

/* ---- stereo.cpp: each eye's picture from the game's one and its depth (stereo=2); the game's DLSS hooked ---- */
struct EyeCam;
struct StereoWarpIn
{
    int slot = -1;                          /* the frame's capture slot (its colour, and the depth copied beside it) */
    ID3D12Resource* color = NULL;           /* the capture's colour; rests in COPY_SOURCE */
    ID3D12Resource* eye[2] = {NULL, NULL};  /* the eyes' swapchain images; rest in RENDER_TARGET */
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN; /* the eyes' format; the colour is read in it too */
    uint32_t width = 0, height = 0;
    float tanHalfV = 1;                     /* the picture's half vertical field of view, as a tangent */
    float eyeHalf = 0.032f;                 /* metres from the middle to each eye */
    float zNear = 0.04f, zFar = 0;          /* the game camera's planes that frame */
    float nearest = 0.2f;                   /* nearer than this shifts as if this near */
};
/* the eyes drawn by turns (stereo=3) */
struct StereoTurnIn
{
    int slot = -1;
    uint32_t serial = 0;                    /* the frame's number: how old each eye's last picture is */
    int drawn = 0;                          /* the eye the game drew: 0 left, 1 right */
    ID3D12Resource* color = NULL;           /* its picture (the capture's); rests in COPY_SOURCE */
    ID3D12Resource* eye[2] = {NULL, NULL};  /* the eyes' swapchain images; rest in RENDER_TARGET */
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    uint32_t width = 0, height = 0;
    Span span[2];                           /* how far each eye's picture reaches */
    V3 right{}, up{}, ahead{}, at{};        /* the head it was drawn from, in the game's world */
    NearBodies bodies;                      /* ... and what of you was close at hand */
    float eyeHalf = 0.032f;                 /* from there to each eye, in the game's metres */
    float zNear = 0.04f, zFar = 0, nearest = 0.2f;
};
bool StereoTurn(ID3D12GraphicsCommandList* list, const StereoTurnIn& in); /* the frame thread: the drawn eye's picture as it is, the other's made */
bool StereoTone(ID3D12GraphicsCommandList* list, int which, ID3D12Resource* from, DXGI_FORMAT hdr, ID3D12Resource* image, DXGI_FORMAT format, uint32_t w, uint32_t h); /* an HDR picture turned into a plain one */
void EyesLabClouds(bool own);          /* lab: fast 3D's clouds each eye's own with whole views too (0.40) */
void GameLopKeep(bool keep);           /* lab: the eye's own reach kept in the camera object through the frame */
void XrMidOld(bool old);               /* lab: the HUD's middle from where its picture was drawn, as 0.39 did */
void StereoLabShader(const wchar_t* path);
extern bool g_labTruth;                /* lab (3D on): the left eye shows what fast 3D would have made of the right one, which the right eye shows as drawn */
void StereoLabBodies(bool on);         /* lab: fast 3D without the bodies' own movement (0.41) */
int EyesBothRun(EyeCam* middle);        /* lab: the run just told to EyesOnDlss was 1 the right eye's, 2 the left one's of a frame drawn for both (else 0) */
bool StereoTruth(ID3D12GraphicsCommandList* list, const StereoTurnIn& in, ID3D12Resource* right); /* lab: ... the frame thread's part */
void XrPaceHeavy(bool heavy);           /* (stereo=3) both eyes drawn while aiming: the frame lock steps along at once */
void GameAimPolicy(int p);              /* lab: the eye order in fast 3D while aiming down a sight (game.cpp g_aimPolicy) */
void StereoTurnTune(int what, float value); /* lab */
void StereoPlanes(float zNear, float zFar); /* the game thread: the VR camera's */
void EyesLabOwn(bool on);
ID3D12Resource* StereoCloudMotion(ID3D12GraphicsCommandList* list, const EyeCam& now, const EyeCam& own, uint32_t w, uint32_t h); /* eyes.cpp, the eyes by turns: where each direction was in the eye's own last view (sets its own compute state) */
void StereoMotionDump(const char* path);    /* lab: the next run's motion vectors - the game's, the eye's own - its depth, raw; the views, to the log */
bool StereoInit(ID3D12Device* dev, ID3D12CommandQueue* queue); /* with the session: the GPU passes */
void StereoRelease(ID3D12CommandQueue* queue); /* after the game's queue drained */
void StereoPoll();                         /* the render thread: hooks the game's DLSS once NGX is loaded */
bool StereoCopyDepth(ID3D12GraphicsCommandList* list, int slot); /* the render thread: the newest depth beside a capture */
bool StereoWarp(ID3D12GraphicsCommandList* list, const StereoWarpIn& in); /* the frame thread: both eyes' pictures */
bool StereoHalf(ID3D12GraphicsCommandList* list, int slot, ID3D12Resource* color, ID3D12Resource* image, DXGI_FORMAT format, uint32_t w, uint32_t h); /* a capture at half its size, into the image's second mip level */
void StereoRequestSnap(const char* path);   /* lab: the next stereo frame's eyes and depth as BMPs */
void StereoOrderTest(int frames);          /* lab: logs the order of the depth grabs and their copies on the GPU queue */
void StereoSetDilate(int texels);          /* lab: how far near edges reach (depth texels to either side; 0 none) */
void StereoNgxLog();                        /* lab: the next DLSS runs' textures, to the log */
ID3D12Resource* StereoNgxOutput(int index); /* lab: the output texture of one of the last two DLSS runs logged */
bool StereoSnapPending();
void StereoSnapDone(bool rgbOrder);         /* after that frame's commands ran */
void StereoStats();

/* ---- hud.cpp ---- */
enum { HUD_VISOR, HUD_ARM, HUD_GAME, HUD_COUNT };
enum { HUD_LEAVE, HUD_LIFT, HUD_HIDE, HUD_WHOLE, HUD_OVER }; /* the game's HUD layer: as it is; its bands taken off; none of it in the second view;
                                                   * the whole of it lifted as a sheet of its own (the war table's cards), none in the second view;
                                                   * all of it taken off and shown over the view (each eye's picture has its own middle then) */
typedef void (*HudBarriersFn)(ID3D12GraphicsCommandList*, UINT, const D3D12_RESOURCE_BARRIER*);
void HudLayer(int mode);                     /* the game thread, each frame: HUD_LEAVE, ... */
int HudLayerMode();
void HudLift(ID3D12GraphicsCommandList* l, ID3D12Resource* layer, HudBarriersFn barriers); /* a recording thread, before the composite */
void HudHide(ID3D12GraphicsCommandList* l, ID3D12Resource* layer, HudBarriersFn barriers);
void HudBandsSize(int w, int h, int* bw, int* bh); /* for a picture of that size */
ID3D12Resource* HudBands(int w, int h);      /* the render thread at a present: this frame's bands (rest in COPY_SOURCE; NULL: not taken off) */
ID3D12Resource* HudWhole(int w, int h);      /* ... HUD_WHOLE, HUD_OVER: this frame's whole layer, resolved (rests in COPY_SOURCE; NULL: not lifted) */
bool HudTrusted();                           /* the layer was looked at and is see-through where it is empty: it can be taken off */
float HudBand();                             /* each band's height, of the picture's */
bool HudListUp();                            /* the stratagem list is down the left side (taken off too) */
void HudPresented();
void HudLookNow();
bool HudSeeThrough();                       /* ... the layer is not known to be opaque where it is empty (another build of the game) */
struct HudView { XrPosef head{}; double now = 0; uint32_t parts = 0; float tanH = 1; int w = 0, h = 0; bool panel = false; XrPosef panelPose{}; float panelW = 0, panelH = 0; };
struct HudQuad { int x, y, w, h; bool inView; XrPosef pose; float sx, sy; }; /* a piece of the bands, and where it shows (inView: view space, else local) */
enum { HUD_QUADS = 12 };
int HudQuads(const HudView& v, HudQuad* out); /* the frame thread */
struct HudInput { bool gun = false, stratagems = false, foot = false; V3 grip{}, fwd{}, up{}, right{}, eye{}; }; /* gun: a weapon out, in a mission; its axes (local space); foot: in a mission, in no vehicle */
void HudKill(int added, int total);         /* the local player's credited kills grew (HF_ON_STAT): the combo */
int HudCombo(float* left);                  /* the combo now (2 or more kills, each less than 3.5 s after the last), or 0; left: 1 .. 0 */
void HudKillStats(int* total, int* best);   /* the mission's kills and its best combo */
uint32_t HudTick(const HudInput& in);        /* the game thread, in play: the parts to show (XrSealFrame), the gun's counter */
void HudStats();
void HudDump(const wchar_t* dir);            /* lab */

/* ---- pictures.cpp ---- */
void Pictures(const char* why);              /* F12 */
void PicturesFrame(uint32_t state, uint32_t presenter, bool calm, double now);
void PictureWrite(const char* name, const uint8_t* rgba, int w, int h, int pitch, int number);

/* ---- graphics.cpp, lua.cpp, notice.cpp ---- */
enum { WALK_GUN, WALK_HEAD, WALK_HAND, WALK_COUNT };
enum { RUN_CLICK, RUN_ALWAYS }; /* where the gun points (no gun out: where you look), where you look, where the left hand points */
int GraphicsLevel(const char* name);        /* the level of that name; GRAPHICS_AUTO, GRAPHICS_CUSTOM */
const char* GraphicsName(int level);
bool GraphicsWindow(int* w, int* h);        /* the window's size = each eye's picture (0: not yet); false: custom */
bool GraphicsInner(int* w, int* h);         /* the size the game draws its world at, once a level is in force */
void GraphicsSet(int level);                /* another level: the game's once no menu is open */
void GraphicsNoShake();                     /* the game's camera shake off in its settings files (at the start, before login) */
bool GraphicsSize(int level, int* w, int* h); /* a level's picture for each eye */
void GraphicsFrame(double now, bool calm);  /* the game thread, each frame: the level wanted made the game's */
void GraphicsCheck();                       /* the game's options were open: look at its settings again */
void GraphicsKeep();                        /* options.cpp's choices kept for the next time */
void GraphicsRepair();                      /* the game's DLSS does not run though the level is in force: set it again */
bool GraphicsRtx();                         /* an NVIDIA RTX card: DLSS */
bool GraphicsFsr();                         /* (0.44) the game's FSR in DLSS's place: a card without DLSS, or upscaler=fsr */
bool GraphicsTwoEyes();                     /* an upscaler the mod knows (DLSS or FSR): both eyes, the scenes around, the ship around a menu */
bool GraphicsBusy();                        /* the game's textures are being made again: one picture meanwhile */
bool GameTrim(float aspect, float* across, float* down); /* game.cpp: what each eye sees of a symmetric picture of that shape, as shares of its width and height (false: not known yet) */
bool GraphicsSettling(double now);          /* the title: not on to the ship yet */
typedef void (*LuaDoneFn)(bool ok, const char* result);
bool LuaRun(const char* code, LuaDoneFn done); /* in the game's Lua, at its next call there; false: not now */
void Notice(const char* title, const char* text); /* shown in front of you for 3.5 s */
void NoticeFrame(const struct InputState& in, double now);
void MonitorNotice(double now);             /* every frame: while VR is not on, why, on the monitor */
void NoticeDump(const wchar_t* dir);        /* lab: its picture as a BMP */
void NoticeFrameAround(const XrPosef& screen, float w, float h, bool on); /* the edge of the menus' flat screen, in the ship */

/* ---- options.cpp ---- */
enum { OPT_GRAPHICS, OPT_3D, OPT_TRIM, OPT_FOVEA, OPT_LOCK, OPT_FRAMEGEN, OPT_WALK, OPT_RUN, OPT_HUD, OPT_HUDSIZE, OPT_COUNTER, OPT_TURN, OPT_EDGES, OPT_LASER, OPT_FLASHLIGHT, OPT_MELEE, OPT_MENUS, OPT_VEHICLES, OPT_WORLD, OPT_HEIGHT, OPT_FORWARD, OPT_VIEW, OPT_RECENTER, OPT_BODY, OPT_BACK, OPT_WEIGHT, OPT_GUNHAND, OPT_RELOAD, OPT_COUNT };
void OptionsInit();                          /* hd2vr.ini is read */
void OptionNext(int option, const char* key); /* an F key (NULL: not a key); said in the headset */
void OptionNextQuiet(int option);            /* the same, with no note in the headset (the flashlight's stick click) */
void OptionSet(int option, int value);
void OptionsKept(char* out, size_t n);       /* what was chosen, as it is kept ... */
void OptionsLoad(const char* kept);          /* ... and taken up again */
void OptionsFrame(InputState* in, bool menu, const XrPosef& screen, float w, float h, double now); /* menu: the game's own is open, on this flat screen */
void OptionsDump(const wchar_t* dir);        /* lab */

/* ---- eyes.cpp: both eyes drawn by the game (stereo=1) ---- */
void EyesIdle();                            /* the game thread, as a frame starts: one picture, unless EyesFrame says both */
bool EyesFrame(void* world, bool want, bool play, uint32_t* unit, uintptr_t* camera); /* ... drawn twice this frame (the second camera given): both eyes, or (not play) a menu and the world around it */
void EyesInstall();                         /* at start: the engine's render-world hooked */
void EyesLogRenders();                      /* lab: the next render-world calls, to the log */
/* what a view was drawn from: the eye's place and axes in the game's world, its reach; eye: the one it is for, by turns (-1 not one alone) */
struct EyeCam { bool apart = false /* each eye's view reaches its own way (trimmed) */; int eye = -1, next = -1 /* the eye of the frame after */; bool known = false; V3 right{}, up{}, ahead{}, at{}; Span span; NearBodies bodies; };
void EyesTurn(const EyeCam& cam);            /* the game thread, before the view is drawn */
bool EyesTurnRun(EyeCam* now, EyeCam* before, EyeCam* own, bool* first); /* a run of DLSS just told to EyesOnDlss: one eye's, by turns - its view, the last
                                            * one drawn (the other eye's), its own last; first: it has none lately */
void* EyesOnDlss(ID3D12GraphicsCommandList* list, void* handle, ID3D12Resource* output, D3D12_RESOURCE_STATES outputState); /* a run of the upscaler (DLSS or
                                           * FSR; its output in that state): the feature or context to run */
void EyesUpscalerMade(void* game, void* own, const char* who); /* the game made its upscaler (handle `game`), and the mod the right eye's beside it (NULL: none) */
void* EyesUpscalerReleased(void* game, const char* who);        /* the game lets its upscaler go: the right eye's to let go too (NULL: none) */
void* EyesUpscalerTwin(void* game);
void StereoLabFsrTwin(int how);
const char* StereoUpscaler();                                   /* "DLSS" or "FSR": the one that ran last (for the log) */                                 /* lab: the right eye's FSR - 0 none, 1 the game's chain as it is, 2 without its allocator */                             /* the right eye's beside this one of the game's (NULL: none, or not the game's) */
void EyesDlssMade(int (*create)(ID3D12GraphicsCommandList*, int, void*, void**), ID3D12GraphicsCommandList* list, int feature, void* params, void* handle);
void EyesDlssReleased(int (*release)(void*), void* handle);
ID3D12Resource* EyesRight();                /* the render thread at a present: this frame's right eye (rests in COPY_SOURCE; NULL none) */
ID3D12Resource* EyesPicture();              /* lab: the right eye's last picture (rests in COPY_SOURCE) */
bool EyesShown(uint32_t* serial);           /* ... which push's frame it shows, by its DLSS runs (false: none ran) */
void EyesPresented();                       /* after each present */
void EyesPrepare(void* world);               /* the game thread, in play with one picture: the second camera made, for the menus */
void EyesStats();
uintptr_t GameCameraObject();               /* game.cpp: the VR camera unit's camera object (0 not found yet) */
uintptr_t GameVrCameraObject();             /* ... the same through its unit, also while forgotten (0 unknown) */
void LabCursorTo(int x, int y);             /* game.cpp: the real cursor to a point of the game's window (lab) */
void LabUnitsNear(float metres);            /* game.cpp: the main world's units near the game's camera, to the log (lab) */
void LabTurn(float degrees);                /* game.cpp: the play space turned (lab) */
void LabSheet(float ahead, float below, float width); /* game.cpp: the war table's sheet placed again (lab) */
uint32_t GameCameraUnit();                  /* game.cpp: the VR camera unit's handle (0 none yet) */
uintptr_t GameFindCameraObject(void* unit); /* game.cpp: another instance of that unit: its camera object (0 none) */
float XrEyeHalf();                          /* xr.cpp: half the headset's eye distance, metres */
ID3D12Device* XrDevice();                   /* xr.cpp: the game's D3D12 device (the session's) */
ID3D12CommandQueue* XrGameQueue();          /* xr.cpp: the game's queue (its swap chain's) */
ID3D12Resource* XrBackBuffer(int i);        /* xr.cpp: a back buffer of the game's swap chain (not kept; NULL none) */

/* ---- rate.cpp: the picture's edges shaded coarser ---- */
enum { FOVEA_COUNT = 4 };
void RateFrame(bool play, const Span* left, const Span* right, const Span* both); /* the game thread, each frame: how far the views reach */
void RateTargets(ID3D12GraphicsCommandList* l, UINT n, bool depth); /* a recording thread: a list bound so many targets */
void RateReset(ID3D12GraphicsCommandList* l);
void RateNext(ID3D12GraphicsCommandList* l, int view);              /* ... at a run of DLSS: the view drawn after it */
void RatePresented();
void RateStats();
void RateLab(int all);
bool StereoRenderSize(int* w, int* h);                              /* stereo.cpp: the size the game draws its world at (its DLSS's input) */

/* ---- render2.cpp: how the engine renders (research tools, lab) ---- */
void Render2Lua(const char* code);          /* lab: runs Lua in the game's state at its next Lua call; what it returns, to the log */
void Render2OpenMenu(int presenter);        /* lab: one of the game's menus opened by hand */
void Render2Install();                      /* lab: the game's viewports followed as they are made */
void Render2Catalog(int w, int h);          /* lab: the engine's colour targets of that size, as it makes them */
void Render2Trace(int presents);            /* lab: D3D12 followed (first call), then the next presents' work traced */
void Render2Timeline(int presents, const char* path); /* lab: the order of the frame's steps across the threads, as a CSV */
void Render2Note(char kind, uint32_t a, uint32_t b, const void* p); /* ... one of them */
void Render2Dump(const char* arg, const wchar_t* dir); /* lab: catalogued textures (number, D3D12 state, ...) as raw files ... */
void Render2DumpAt(ID3D12GraphicsCommandList* l); /* ... copied just before the frame's last DLSS run */
void Render2TracePresent();                 /* xr.cpp at each present */
void Render2TraceDlss(ID3D12GraphicsCommandList* list, int run); /* eyes.cpp at each run of the game's DLSS */
void XrRequestSnapshotOf(ID3D12Resource* texture, int state, const char* path); /* lab: a texture (in that D3D12 state) as a BMP */

/* ---- gputime.cpp (lab): what the GPU spends a frame on ---- */
void GpuTime(int presents);
void GpuPresent();
void GpuPso(ID3D12GraphicsCommandList* l, void* pso);
void GpuDraw(ID3D12GraphicsCommandList* l);
void GpuTargets(ID3D12GraphicsCommandList* l, UINT n, const D3D12_CPU_DESCRIPTOR_HANDLE* rt, const D3D12_CPU_DESCRIPTOR_HANDLE* depth);
void GpuDispatch(ID3D12GraphicsCommandList* l, bool after, UINT x, UINT y, UINT z);
void GpuRun(ID3D12GraphicsCommandList* l, int run);

/* ---- input.cpp ---- */
void InputHold(WORD vk, bool down);      /* level: held while true (a virtual key, or KEY_SCAN | a scan code) */
void InputHold(const Key& key, bool down);   /* (a key the player has not bound: the gamepad's button for it) */
void InputTap(const Key& key, int ms = 60);  /* the way its binding wants it: pressed, twice, long */
void InputTap(WORD vk, int ms = 60);     /* press, release after ms */
void InputMouse(int dx, int dy);
void InputWheel(int steps);              /* mouse wheel steps (+ up / away) */
void InputUpdate();                      /* timers; releases everything while the game is not in front */
void InputReleaseAll();
bool GameFocused();
bool InputSandboxed();                   /* HellForge's sandbox is on: no key or mouse move of the mod's arrives */
bool InputSettled();                     /* the game in front for half a second, no Alt held: a lone key is safe */
WORD ParseKey(const char* name, WORD fallback);
void FocusKeep(bool controllerUsed);     /* the game's window back in front (a controller is used while it is not) */
void CursorConfine(int mode);            /* 0 free; 1 menus: the window's visible part; 2 play: a small spot in its middle */
bool WindowVisible(RECT* client, RECT* visible); /* on the screen: the game's picture, and what the monitor shows of it */
void AccessibilityKeysOff();             /* Sticky/Filter/Toggle Keys shortcuts off for the session (five Shift taps!) */
void AccessibilityKeysRestore();

/* ---- binds.cpp ---- */
void BindsFromIni(const char* (*text)(const char* section, const char* key));
void BindsLoad();                        /* the game's bindings with the player's own; again when their file changed */

/* ---- pad.cpp ---- */
struct PadState { WORD buttons = 0; uint8_t lt = 0, rt = 0; int16_t lx = 0, ly = 0, rx = 0, ry = 0; };
#define PAD_DUP 0x0001
#define PAD_DDOWN 0x0002
#define PAD_DLEFT 0x0004
#define PAD_DRIGHT 0x0008
#define PAD_START 0x0010
#define PAD_BACK 0x0020
#define PAD_LS 0x0040
#define PAD_RS 0x0080
#define PAD_LB 0x0100
#define PAD_RB 0x0200
#define PAD_A 0x1000
#define PAD_B 0x2000
#define PAD_X 0x4000
#define PAD_Y 0x8000
void PadTryInstall(HfMod* mod);          /* hooks XInput once the game has loaded it (called until it has) */
bool PadPolled();                        /* the game read XInput in the last few seconds */
void PadButton(WORD buttons, bool down, int ms = 0, bool twice = false); /* in play: a button of the virtual pad held; ms: pressed for so long */
WORD PadButtons();                       /* ... those held now */
void PadSet(const PadState& state);      /* what the virtual pad reports (it connects with the first call) */
void PadStats();

/* ---- body.cpp ---- */
struct Avatar
{
    uint32_t entity = 0;        /* the local Helldiver's entity */
    uint32_t unit = 0;          /* its unit handle */
    bool skeleton = false;
    int head = -1, root = 0;
    int arm[2][4] = {{-1, -1, -1, -1}, {-1, -1, -1, -1}}; /* per hand: shoulder, elbow, wrist, attach */
};
extern Avatar g_avatar;
void BodySetAvatarEntity(uint32_t entity);
uint32_t BodyAvatarEntity();             /* the local Helldiver's entity, as soon as it is known */
bool BodyRefresh(uintptr_t world, V3 cameraPos); /* finds the unit and skeleton; false while there is none */
#define WORLD_UNITS 0x2305B8u            /* a world's unit count (u32), then at +8 its Unit* array */
#define WORLD_RENDER_POSE 0x230920u      /* a world's last render pose (4x4 rows) */
bool BodyUpdate();                       /* world poses from the current local ones */
bool BodyNodeWorld(int node, V3* position, M3* rotation);
void BodySolveArm(int hand, V3 attachPos, const M3& attachRot, V3 bodyRight, V3 bodyForward, bool wrist = false); /* wrist: the wrist's own target, not its wield node's */
void BodyHideHead();
void BodyCaptureOverrides();             /* after the IK: the bones' local poses, for the engine's world step */
void BodyClearOverrides();
void BodyApplyOverrides(void* sg, void* local); /* from the world-from-local hooks (any thread) */
bool BodyForearm(int hand, V3* elbow, V3* wrist);
bool BodyForearmTurn(int hand, M3* rot); /* its axes (world) */
extern float g_padAt[4];                 /* game.cpp: where the arm pad lies on the forearm: from the elbow, out of its middle (metres), about it (degrees), aside */
void BodyStats();
/* The item the right hand holds (a grenade, a stratagem ball) drawn in the left hand at this pose (world), this frame. */
void BodyItemToLeft(bool on, V3 attachPos, const M3& attachRot);
void BodyItemToRight(bool on, V3 attachPos, const M3& attachRot); /* ... and what the left hand holds in the right */
bool BodyCaptureRest();                  /* the standing pose (the ship, idle) the torso takes in play */
bool BodyRestKnown();
M3 BodyMirrorWrist(const M3& left);      /* a left wrist's axes as the right one's on the other side */
V3 BodyHeadRest();                       /* the head bone from the feet in the standing pose (the root's frame), at his size now */
float BodyHeadTall();                    /* ... its height as the game has him */
void BodySize(float share);              /* each body pass, after BodyUpdate: all his bones' places this much further apart */
float BodyShare();
void BodyLabKeep();
void BodyLabDrift();
bool BodyWristMiss(int hand, V3* miss);  /* how far the drawn wrist fell short of where it was to be (world) */
/* The upper body in the standing pose, facing chestYaw (world), its head bone moved to headTarget (world); the chest's
 * frame (rows right, forward, up) out. Before the arm IK, in the body pass. */
bool BodyTorso(float chestYaw, V3 headTarget, M3* frame);
void BodyPointRight(V3 pointDir);        /* the right hand turned so its index points along pointDir (world), the others curled */
bool BodyIndexTip(V3* tip);              /* the drawn right index fingertip (world) */
bool BodyAttachWorld(int hand, V3* p, M3* r); /* a hand's wield node as drawn (world) */
int BodyNodeCount();                      /* his skeleton's nodes */
bool BodyNodeUnder(int node, int top);    /* node is below (or is) top in his skeleton */

/* ---- weapons.cpp ---- */
enum { LASER_NONE, LASER_GAME, LASER_RED }; /* the game's green one, while the Helldiver aims; the mod's red one, along the shots' line */
void WeaponsInstall(HfMod* mod);
void StimInstall(HfMod* mod);            /* stim.cpp: the game's syringe, learnt at the first stim used */
void StimUsed();                          /* a stim went in: what the game links to the Helldiver is looked at */
bool StimHold(bool on);                   /* each frame: the syringe in the left hand (true while shown) */
void CarryInstall(HfMod* mod);           /* carry.cpp: the units linked to the Helldiver (guns put away, a backpack) */
void CarryLinked(void* world, void* child, int32_t childNode, void* parent, uint16_t parentNode); /* (WorldLinkUnit's hook) */
void CarryFrame(int mode);               /* each game frame: 0 all of him drawn, 1 guns put away hidden, 2 his hands only */
void CarryAfterWorld(void* sg, void* world); /* (the world-from-local hook, after it ran: the arm pieces' bones) */
void CarryAfterScene();                  /* (after the scene update: the same, where that step did not run) */
void CarryStats();
void CarryLab(const char* what, const char* arg);
void GraphicsLabFx(const char* lua);     /* lab: Lua set() lines run with the next level's settings (forced) */
void WeaponsSetAim(bool valid, V3 origin, V3 dir, V3 gameDir, V3 camPos, bool bothHands); /* where shots leave and go (world); both hands on the gun: both kick */
struct GunPoints
{
    bool haveRoot = false, haveMuzzle = false, haveSight = false, haveLeft = false, haveMag = false;
    V3 root{}, fwd{}, muzzle{}, sight{}; /* world */
    M3 rot{};                            /* the gun's right, forward, up (world) */
    V3 left{}, mag{};                    /* in the gun's frame, from its root (where the right hand holds it): the left wrist, the magazine */
    M3 leftRot{};                        /* the left hand's, in the gun's frame */
    uint32_t unit = 0;
    const char* name = "";
};
bool WeaponsGunPoints(GunPoints* out);       /* the held gun's own joints as drawn this frame (world); false: not known */
bool WeaponsMagNode(uint32_t* unit, int* node, int* parent); /* (0.44) the held gun's magazine joint (attach_mag) and the node it hangs from; false: none */
bool BodyGunNodePose(uint32_t unit, int node, int parent, V3 pos, const M3& rot, float scale, float* local15); /* (0.44) the local pose (rotation rows, place,
                                             * scale) that puts a node of a gun at that world pose (rot: unit rows), from its parent's last world pose */
void BodyGunNodeSet(uint32_t unit, int node, const float* local15); /* (0.44) that local pose written in at the unit's world step from now on; NULL: none */
struct HeldWeapon { const char* name = ""; bool melee = false, noSight = false; float tilt = 0, ergonomics = 0; }; /* tilt: weapon_tilt's, degrees; ergonomics: the game's own number, 0 unknown */
void WeaponsEach(void (*each)(uint64_t resource, const char* name, void* user), void* user);
const HeldWeapon& WeaponsHeld();             /* what the hand holds (weaponnames.h); an unknown one: no name */
const char* WeaponsName(uint64_t resource);  /* "" unknown */
extern bool g_labMelee;                      /* lab: any gun held and swung as a melee weapon */
void WeaponsFlashlight(bool on);             /* every frame with a gun in the hand: its flashlight automatic or off */
uint32_t WeaponsUnitOf(uint32_t entity);      /* an entity's unit (0 none) */
bool WeaponsVehicleAt(V3 p, float within, struct Ride* out); /* the nearest vehicle or mech: its unit and where it stands (world) */

/* ---- melee.cpp: blows by contact ---- */
void MeleeInstall(HfMod* mod);
bool MeleeReady();                       /* the game's own hit boxes can be switched on (this build, the Helldiver among its attackers) */
void MeleeHand(int hand, bool strikes, float speed, uint64_t weapon, float club); /* each frame of play: how fast what it strikes with goes */
void MeleeEnd();
void MeleeStats();

/* ---- switches.cpp: the held gun's fire mode, zoom, light ... ---- */
struct SwitchesIn { bool both = false, fires = false; float trigger = 0; XrVector2f stick{}; V3 grip{}, fwd{}, up{}, right{}, eye{}; double now = 0; }; /* both: both hands on a gun; trigger: the left one */
void SwitchesTick(const SwitchesIn& in);
bool SwitchesOn();                       /* the right stick is theirs */
void SwitchesLog();                      /* lab */

/* ---- ride.cpp: a gun that stands by itself, a mech, a car ---- */
enum { RIDE_NONE, RIDE_GUN, RIDE_MECH, RIDE_CAR };
struct Ride
{
    int what = RIDE_NONE;
    bool driver = false;        /* in a car: at its wheel */
    uint32_t unit = 0;          /* the vehicle (0 none) */
    bool mech = false;          /* ... walks: one of the four exosuits */
    uint64_t kind = 0;          /* its entity resource (what vehicle it is) */
    V3 in{};                    /* where you sit in it (its frame: right, forward, up), as last seen */
    V3 at{};                    /* where it stands (world), as last read */
    M3 rot{};                   /* its right, forward, up */
    double boardedAt = -10;     /* beside a vehicle with nothing in the hands: getting in (no aim key: it is a mech's gun) */
};
extern Ride g_ride;
void RideSee(bool mission, V3 root, const M3& body, V3 headBone, double now);
float RideTurned(bool* boarded);
bool RideEye(V3 headBone, V3* eye);
bool RideBehind();                       /* the vehicle is seen from behind */
bool RideEyeBehind(V3 ahead, V3* eye);
void RideGameCamera(V3 camera);          /* where the game has its own */
V3 RideCarry(V3 world);
struct Drive { float steer = 0, gas = 0, brake = 0; }; /* steer: -1 left .. 1 right */
Drive RideDrive(const struct InputState& in, V3 right, double now); /* right: the car's, in local space */
bool RideOnWheel(int hand);
bool RideSeatPad();                      /* a big vehicle's seat with a gun: the triggers go to the game's pad too */
float WeaponsTargetRange(); /* metres along the game camera's ray to what its recent shots aimed at; 0: none lately */
float WeaponsClimb();       /* radians the drawn gun climbs now: the game's recoil on its shots, and a kick a shot */
void WeaponsStats();
enum { AMMO_NONE, AMMO_MAGAZINE, AMMO_ROUNDS, AMMO_HEAT };
struct Ammo { int kind, rounds, capacity, spare; float heat; bool locked; }; /* capacity 0: unknown; spare magazines, rounds or heatsinks; heat 0..1; locked: overheated */
bool WeaponsHeldAmmo(Ammo* out);             /* the held weapon's; false: it counts none */
extern volatile ULONGLONG g_lastKickMs;      /* GetTickCount64 of the last shot's kick in the hand */
extern bool g_emoteWheel;                    /* the emote wheel is open (the left hand raised, its grip closed) */
extern bool g_commandWheel;                  /* ... the one of commands to the squad (the right hand empty, the left trigger held) */
bool VitalsHealth(uint32_t avatar, int* health, int* maximum); /* the Helldiver's health now and at most */
bool VitalsMissionLeft(float* seconds);                       /* the mission's countdown */
extern uint32_t g_heldEntity, g_selection; /* from HF_ON_WEAPON */
extern volatile LONG g_heldChanges;          /* counts every HF_ON_WEAPON (the held entity changed) */
extern uint64_t g_heldResource;              /* the held entity's resource */
extern uint32_t g_slotEntity[4];             /* the item last seen in slots 1 primary, 2 secondary, 3 support (this Helldiver) */

/* ---- panel.cpp ---- */
static const int kPanelPxW = 640, kPanelPxH = 400; /* the arm pad's image: landscape, along the forearm */
struct PanelInput
{
    bool visible = false;
    bool map = false;           /* in a mission: the mission's map (else the radar) */
    bool radar = false;         /* in a mission: the radar when there is no map (on the ship: the frame rate line alone) */
    bool front = false;         /* held up in front of you, not on the forearm */
    V3 me{};                    /* the Helldiver's feet (world) */
    float heading = 0;          /* where the view looks (world yaw, radians) */
};
void PanelTick(const PanelInput& in);
void PanelSetStatus(const char* text);   /* the frame rate line */
void PanelSetAmmo(const char* text);     /* the held weapon's ammunition, beside it ("" none) */
void PanelSetVitals(int health, int maximum, float missionLeft); /* in a mission: health (-1 unknown) and time left (-1) */
void MapLog();                           /* lab: what the map knows, to the log, and the pad's image to pad.bmp */
void MapSign(float sx, float sy);        /* lab: the generator-to-world axes' signs */

/* ---- keys.cpp: keys pressed with the pointer (the stratagem keypad) ---- */
struct KeyPanel { V3 c, right, up, n; float scale, halfU, halfV; }; /* local space; scale: metres a unit; half extents, units */
struct KeyRect { float u, v, hu, hv; };                               /* a key's centre and half size, units */
struct KeyPress
{
    int hover = -1;                    /* the key under the tip (-1 none) */
    float u = 0, v = 0, z = 1;         /* the tip over the panel: units across and up, metres above it */
    float prevZ = 1;
    bool armed = false, aboutToPress = false, nearKeys = false;
    int downKey = -1;                  /* the key the tip pressed and has not lifted from (a slide to another presses it) */
    int slides = 0;                    /* presses made by sliding (the log) */
    double lastPressAt = 0;
};
void KeyPressReset(KeyPress& s);         /* as the keys come up: a tip already on them does not press */
int KeyPressTrack(KeyPress& s, const KeyPanel& p, V3 tip, const KeyRect* keys, int n, double now); /* the key pressed now, or -1 */
void PointerShow(bool on, V3 from, V3 tip, V3 eye, const KeyPress* s); /* the stick and, near the keys, the dot at its tip */

/* ---- terminal.cpp: interaction mode - terminals, the extraction's code pad, valves, worked as a gamepad ---- */
struct TerminalSense
{
    double now = 0;
    bool mission = false;       /* in a mission on the ground, not down, no menu, the stratagems shut */
    bool interact = false;      /* Y went down this frame */
    bool stickPushed = false;   /* the left stick pushed (walking) */
    bool used = false;          /* Y, or the free hand reached out and closed, this frame */
    bool handsTaken = false;    /* a weapon chosen, none in his hands (the game took it: he uses something) */
    V3 root{};                  /* the Helldiver's feet (world) */
};
void TerminalUpdate(const TerminalSense& s);
bool TerminalActive();                         /* in use: nothing else of play */
bool TerminalTaken();                          /* the game has the Helldiver at one: the arrow keys are held by terminal.cpp */
void TerminalKey(int dir);               /* an arrow from the keys on the arm (0 up .. 3 left) */
void TerminalFrame(const InputState& in, double now); /* this frame's pad from the controllers (before they are cleared), the card */
bool TerminalPad(PadState* p);                 /* its pad buttons and left stick into p; false when it is off */
void TerminalLab(bool on);                     /* lab: interaction mode by hand */

/* ---- strat.cpp ---- */
struct StratInput
{
    bool play = false;          /* in play (not a menu's flat screen: closing there throws nothing) */
    bool combo = false;         /* left trigger and grip held: the stratagem menu */
    bool padValid = false;      /* the keypad's frame on the left forearm (local space): centre, right, up, normal */
    V3 c{}, right{}, up{}, n{};
    bool tipValid = false;
    V3 tipFrom{}, tip{};        /* the pointer (local): from the right controller's aim origin to the tip that presses */
    XrVector2f stick{};         /* the right stick: flicks enter arrows too */
    V3 eye{};                   /* the head (local), for the hologram and the fingertip to face */
    V3 leftVelWorld{};          /* the left hand's throw (world, m/s) */
};
void StratTick(const StratInput& in);
bool StratOpen();                        /* the stratagem menu is held */
int StratTerminalKeys(const StratInput& in, bool on); /* the keys on the arm at a terminal: the arrow pressed, -1 none */
void StratActivated(uint32_t type);      /* HF_ON_STRATAGEM: its cooldown on the hologram starts */
void StratMissionReset();                /* a mission began or ended: cooldowns and uses start over */
bool StratKeyFrame(int key, V3* centre, V3* normal); /* lab: a keypad key's centre and the keypad's normal (local) */
bool StratBallInHand();                  /* a called stratagem is in the left hand, to throw */
bool StratCocked();                      /* the ball in hand and the menu still held: game.cpp holds the fire key for it */
void StratLogLoadout();
void StratDumpImages(const wchar_t* dir, int input); /* lab */

/* ---- game.cpp ---- */
void Tick();                             /* the render step, game thread */
extern uint32_t g_hudParts;              /* the HUD's parts to show with this step's picture (HudTick) */
bool CameraBeforeSync(void* camera);     /* CameraSyncFrustum's detour: the game camera keeps the headset's field of view; true: it holds an eye's own view now ... */
void CameraAfterSync(void* camera);      /* ... and gets the symmetric one back */
float GameHudAcross();                   /* the HUD layer's half width as it was sized up to 0.38, a tangent */
void BodyPass();                         /* before the main world's scene update: the eye, the torso, the arms */
extern double g_bodyPassAt;             /* (0.44) when the body pass last drove the body */
int BodySyncNodes(int* out, int max, int attach[2]); /* (0.44) the torso's and arms' nodes teammates are told of; the hands' attach nodes */
/* netbody.cpp (0.44): the VR body as teammates see it */
void NetBodyInit();
void NetBodyPlayer(uint64_t peer, uint32_t entity, bool local); /* a player on the ground */
void NetBodyPass();                      /* before the main world's scene update: the others' bones */
void NetBodyApply(void* sg, void* local); /* a unit's world step */
void NetBodySend(bool driving);          /* Tick: twenty times a second, while the body pass drives this Helldiver */
void NetBodyLabLoop(float seconds, float turn);
void NetBodyLabDump();
/* A throw let go: the hand's velocity (world). Fast enough, the game's aim turns to the hand's direction first and the
 * game's own throw follows it: the grenade key let go (X held), the fire key let go (held for a stratagem ball, or by
 * the right trigger), or a fire tap (a ball that had no time to wind up). */
enum { THROW_GRENADE_KEY, THROW_FIRE_HELD, THROW_FIRE_TAP };
void ThrowRelease(V3 worldVelocity, int how);
void GameSetPerson(bool first);          /* first or third person */
void GameRecenter();
V3 GameLocal(V3 world);                  /* a place of the game's world in the room's space */
V3 GameAhead();                          /* lab: ahead of the play space (world) */
void LabWindowSize(int w, int h);

/* ---- main.cpp ---- */
uint32_t GameState();                    /* HF_STATE_... */
bool LocalOnGround();                    /* the local Helldiver landed this mission and is not down */
bool LocalIsDown();                      /* the local Helldiver died and has not landed again */

/* ---- lab.cpp (development: lab.ini in the mod folder; a stand-in headset answers, xrfake.cpp) ---- */
void LabInit();
bool LabActive();                        /* lab.ini: the stand-in OpenXR runtime and the lab's commands */
const wchar_t* LabDir();
void LabPoll();
void LabBeacon(const float* at);          /* where the last stratagem went off */
bool LabInput(InputState* out);          /* the stand-in headset's made-up head and controllers */
XrResult XRAPI_CALL XrFakeGetInstanceProcAddr(XrInstance instance, const char* name, PFN_xrVoidFunction* function);
void XrFakeSetRate(int hz);
void XrFakeHead(float deg, float hz);
void XrFakeFloor(float m);
void XrFakeRoll(float deg);
void XrFakeHeadset(bool there);
void XrFakeMeta(bool on);                /* the stand-in shows projection layers as Meta's PC runtime does */
void XrFakeReach(float deg);             /* how far "view" looks to each side */
void XrLabCrop(bool on);
void LabHands();                            /* the animated wrists against the places the gun's model has for them */
void LabPad(PadState* p);                   /* the command pad: in place of the controllers' */
void XrFakeChainLimit(int n);            /* the stand-in's most swapchains at once (SteamVR: 16) */
void XrFakeSteady(int n);               /* spots of the next n pictures, one after the other */
void XrFakeView(const char* path);      /* what each eye would see of the next frame, every layer in it: two BMPs */

/* engine functions (main.cpp resolves them) */
typedef void (*SetPoseFn)(uint32_t unit, int32_t node, const float* pose);
typedef void (*UpdateUnitFn)(void* world, void* unit);
typedef void* (*UnitFromHandleFn)(uint32_t unit);
typedef void* (*MainWorldFn)(void);
typedef const float* (*WorldPoseFn)(uint32_t unit, int32_t node);
typedef const float* (*LocalPoseFn)(uint32_t unit, int32_t node);
typedef uint32_t (*NodeFn)(uint32_t unit, uint32_t name);
typedef uint8_t (*HasNodeFn)(uint32_t unit, uint32_t name);
typedef uint32_t (*ParentFn)(uint32_t unit, int32_t node);
typedef uint32_t (*CountFn)(uint32_t unit);
typedef void (*CameraSyncFn)(void* camera);
typedef uint8_t (*AliveFn)(uint32_t unit);
struct Engine
{
    AliveFn alive;                   /* 1 while a unit handle names a unit that exists (the Unit table +0x720) */
    CameraSyncFn cameraSyncFrustum;  /* optional: the field of view */
    CameraSyncFn cameraSyncRange;    /* optional: the near plane */
    SetPoseFn setLocalPose;
    UpdateUnitFn updateUnit;
    UnitFromHandleFn unitFromHandle;
    MainWorldFn mainWorld;
    WorldPoseFn worldPose;
    LocalPoseFn localPose;
    NodeFn node;
    HasNodeFn hasNode;
    ParentFn parent;
    CountFn nodeCount;
};
extern Engine g_eng;

static inline Q ToQ(const XrQuaternionf& q) { return {q.x, q.y, q.z, q.w}; }
static inline V3 ToV(const XrVector3f& v) { return {v.x, v.y, v.z}; }
/* a quad layer's pose: its axes (right, up, facing) and centre, local space */
static inline XrPosef Pose(V3 right, V3 up, V3 n, V3 c)
{
    Q q = QFromAxes(right, up, n);
    return {{q.x, q.y, q.z, q.w}, {c.x, c.y, c.z}};
}
/* Seconds on the performance counter (GetTickCount64 steps in 15.6 ms: too coarse for presses and taps). */
static inline double NowSeconds()
{
    static LONG64 freq;
    LARGE_INTEGER c;
    if (!freq) { LARGE_INTEGER f; QueryPerformanceFrequency(&f); freq = f.QuadPart; }
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart / (double)freq;
}
