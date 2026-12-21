/* HD2 VR: init, settings, events and the engine hooks. See common.h for the modules. */
#include "common.h"

const HfApi* g_hf;
HfMod* g_mod;
Settings g_cfg;
wchar_t g_modDir[MAX_PATH];
Engine g_eng;

static bool FileExists(const wchar_t* path) { return GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES; }

/* The mod's folder (hd2vr.ini, bin\openxr_loader.dll) as HellForge has it - whatever its name, unpacked or from a zip. */
static void FindModDir()
{
    const char* folder = g_hf->mod_folder(g_mod);
    if (folder) MultiByteToWideChar(CP_UTF8, 0, folder, -1, g_modDir, MAX_PATH);
    size_t n = wcslen(g_modDir);
    while (n && (g_modDir[n - 1] == L'\\' || g_modDir[n - 1] == L'/')) g_modDir[--n] = 0;
}

/* ---- settings ---- */

static wchar_t g_ini[MAX_PATH];
/* (the file's own text is plain ASCII; its path may be in any script) */
static const char* IniText(const char* section, const char* key)
{
    static char text[256];
    wchar_t s[32], k[64], t[256];
    swprintf(s, 32, L"%hs", section);
    swprintf(k, 64, L"%hs", key);
    GetPrivateProfileStringW(s, k, L"", t, 256, g_ini);
    if (!WideCharToMultiByte(CP_ACP, 0, t, -1, text, sizeof text, NULL, NULL)) text[0] = 0;
    return text;
}
static float IniFloat(const char* section, const char* key, float fallback)
{
    const char* text = IniText(section, key);
    return text[0] ? (float)atof(text) : fallback;
}
static int IniInt(const char* section, const char* key, int fallback)
{
    const char* text = IniText(section, key);
    return text[0] ? atoi(text) : fallback;
}

void LoadSettings()
{
    swprintf(g_ini, MAX_PATH, L"%ls\\hd2vr.ini", g_modDir);
    if (!FileExists(g_ini)) { LOG("settings: no %ls; defaults", g_ini); return; }
    Settings& c = g_cfg;
    c.cameraOverride = IniInt("vr", "camera_override", c.cameraOverride);
    c.firstPerson = IniInt("vr", "first_person", c.firstPerson);
    c.usePosition = IniInt("vr", "use_position", c.usePosition);
    c.positionScale = IniFloat("vr", "position_scale", c.positionScale);
    c.verticalFovDeg = Clampf(IniFloat("vr", "vertical_fov_deg", c.verticalFovDeg), 20, 150);
    c.stereo = IniInt("vr", "stereo", c.stereo);
    if (c.stereo < 0 || c.stereo > 3) c.stereo = 1;
    c.trimViews = IniInt("vr", "trim_views", c.trimViews) != 0;
    c.foveation = (int)Clampf((float)IniInt("vr", "foveation", c.foveation), 0, FOVEA_COUNT - 1);
    const char* gen = IniText("vr", "frame_generation");
    c.frameGen = !_stricmp(gen, "on") || !strcmp(gen, "1") ? FRAMEGEN_ON : !_stricmp(gen, "off") || !strcmp(gen, "0") ? FRAMEGEN_OFF : FRAMEGEN_AUTO;
    const char* aim = IniText("vr", "fast_aim");
    c.fastAim = !_stricmp(aim, "by_turns") || !strcmp(aim, "0") ? 0 : 3;
    const char* crop = IniText("vr", "crop_views");
    c.cropViews = !crop[0] || !_stricmp(crop, "auto") ? 2 : atoi(crop) != 0;
    c.stereoStrength = Clampf(IniFloat("vr", "stereo_strength", c.stereoStrength), 0, 2);
    c.stereoNearM = Clampf(IniFloat("vr", "stereo_near_m", c.stereoNearM), 0.05f, 2);
    c.frameLock = IniInt("vr", "frame_lock", c.frameLock) ? 1 : 0;
    c.maxFps = Clampf(IniFloat("vr", "max_fps", c.maxFps), 0, 1000);
    c.bodyFollowsView = IniInt("control", "body_follows_view", c.bodyFollowsView);
    c.steerPitch = IniInt("control", "steer_pitch", c.steerPitch);
    c.invertPitch = IniInt("control", "invert_pitch", c.invertPitch);
    c.cinemaAuto = IniInt("vr", "cinema_auto", c.cinemaAuto);
    c.drop3d = IniInt("vr", "drop_3d", c.drop3d);
    c.down3d = IniInt("vr", "down_3d", c.down3d);
    c.aimWithView = IniInt("vr", "aim_with_view", c.aimWithView);
    c.scenes360 = IniInt("vr", "scenes_360", c.scenes360);
    c.blindSurfaces = IniInt("vr", "blind_surfaces", c.blindSurfaces);
    c.menuVr = IniInt("vr", "menu_in_world", c.menuVr);
    c.hud = IniInt("hud", "hud", c.hud);
    if (c.hud < 0 || c.hud >= HUD_COUNT) c.hud = HUD_VISOR;
    c.hudSize = Clampf(IniFloat("hud", "hud_size", c.hudSize), 0.3f, 2.5f);
    c.hudDistance = Clampf(IniFloat("hud", "hud_distance_m", c.hudDistance), 0.4f, 10);
    c.hudSpread = Clampf(IniFloat("hud", "hud_spread", c.hudSpread), 0.4f, 1.6f);
    c.gunCounter = IniInt("hud", "gun_counter", c.gunCounter);
    c.pictures = IniInt("hud", "pictures", c.pictures);
    c.cinemaWidth = Clampf(IniFloat("vr", "cinema_width_m", c.cinemaWidth), 0.5f, 10);
    c.cinemaDistance = Clampf(IniFloat("vr", "cinema_distance_m", c.cinemaDistance), 0.5f, 10);
    c.windowWidth = IniInt("vr", "window_width", c.windowWidth);
    c.windowHeight = IniInt("vr", "window_height", c.windowHeight);
    const char* level = IniText("vr", "graphics");
    if (level[0]) c.graphics = GraphicsLevel(level);
    const char* up = IniText("vr", "upscaler");
    c.upscaler = !_stricmp(up, "dlss") ? 1 : !_stricmp(up, "fsr") ? 2 : 0;
    c.autoSize = IniInt("vr", "auto_size", c.autoSize);
    c.nativeMax = (int)Clampf((float)IniInt("vr", "native_max", c.nativeMax), 1280, 4096);
    c.twoHanded = IniInt("hands", "two_handed", c.twoHanded);
    c.meleeSpeed = Clampf(IniFloat("hands", "melee_swing_speed", c.meleeSpeed), 1.5f, 10);
    c.meleeContact = IniInt("hands", "melee_contact", c.meleeContact) != 0;
    {
        const char* hand = IniText("hands", "gun_hand");
        c.triggerMap = !_stricmp(IniText("hands", "left_trigger"), "map");
        c.gunMirror = IniFloat("hands", "left_gun_mirrored", 1) != 0;
        c.gunHand = !_stricmp(hand, "left") ? 1 : !_stricmp(hand, "left_sticks") ? 2 : 0;
    }
    c.weaponWeight = (int)Clampf((float)IniInt("hands", "weapon_weight", c.weaponWeight), 0, 2);
    c.reloadByHand = !_stricmp(IniText("hands", "reload"), "hand");
    c.vignette = IniInt("vr", "vignette", c.vignette);
    c.physicalCrouch = IniInt("control", "physical_crouch", c.physicalCrouch);
    c.physicalCrouchM = Clampf(IniFloat("control", "physical_crouch_m", c.physicalCrouchM), 0.1f, 1.0f);
    c.controlFov = IniInt("vr", "control_fov", c.controlFov);
    c.fovMarginDeg = Clampf(IniFloat("vr", "fov_margin_deg", c.fovMarginDeg), 0, 20);
    c.nearClip = Clampf(IniFloat("vr", "near_clip", c.nearClip), 0.01f, 0.5f);
    c.mouseDelayFrames = (int)Clampf((float)IniInt("control", "mouse_delay_frames", c.mouseDelayFrames), 0, 8);
    c.eyeForward = Clampf(IniFloat("vr", "eye_forward", c.eyeForward), -0.1f, 0.35f);
    c.mountedUp = Clampf(IniFloat("vr", "mounted_up", c.mountedUp), -0.5f, 2);
    c.mechUp = Clampf(IniFloat("vr", "mech_up", c.mechUp), -0.5f, 4);
    c.carUp = Clampf(IniFloat("vr", "car_up", c.carUp), -0.5f, 1);
    c.vehicleSeat = IniInt("vr", "vehicle_seat", c.vehicleSeat) != 0;
    c.worldScale = Clampf(IniFloat("vr", "world_scale", c.worldScale), 0.7f, 1.4f);
    c.eyeUp = IniFloat("vr", "eye_up", c.eyeUp);
    c.eyeLift = Clampf(IniFloat("vr", "height_m", c.eyeLift), -0.3f, 0.3f);
    c.heightAuto = !_stricmp(IniText("vr", "height_m"), "auto");
    c.headSmoothing = IniFloat("vr", "head_smoothing", c.headSmoothing);
    c.hideHead = IniInt("vr", "hide_head", c.hideHead);
    c.hideBack = IniInt("vr", "hide_back", c.hideBack) != 0;
    {
        const char* body = IniText("vr", "body");
        if (!_stricmp(body, "hands")) c.handsOnly = 1;
        else if (!_stricmp(body, "whole")) c.handsOnly = 0;
    }
    c.torsoFollow = IniInt("vr", "torso_follows_head", c.torsoFollow);
    c.skipTitle = IniInt("vr", "skip_title", c.skipTitle);
    c.driveGameCamera = IniInt("control", "drive_game_camera", c.driveGameCamera);
    c.mouseGain = Clampf(IniFloat("control", "mouse_gain", c.mouseGain), 0.05f, 1.0f);
    c.aimLead = Clampf(IniFloat("control", "aim_lead", c.aimLead), 0, 1.5f);
    c.mouseDegPerCount = Clampf(IniFloat("control", "mouse_deg_per_count", c.mouseDegPerCount), 0.002f, 2.0f);
    c.walkDirection = IniInt("control", "walk_direction", c.walkDirection);
    if (c.walkDirection < 0 || c.walkDirection >= WALK_COUNT) c.walkDirection = 0;
    {
        const char* run = IniText("control", "running");
        if (!_stricmp(run, "always") || !strcmp(run, "1")) c.run = RUN_ALWAYS;
    }
    c.walkStick = IniInt("control", "walk_stick", c.walkStick);
    c.turnMode = IniInt("control", "turn_mode", c.turnMode);
    c.snapDeg = IniFloat("control", "snap_turn_deg", c.snapDeg);
    c.smoothDegPerSec = IniFloat("control", "smooth_turn_deg_per_sec", c.smoothDegPerSec);
    c.menuInput = (int)Clampf((float)IniInt("control", "menu_input", c.menuInput), 0, 2);
    c.keepFocus = IniInt("control", "keep_focus", c.keepFocus);
    c.armIk = IniInt("hands", "arm_ik", c.armIk);
    c.weaponPitchDeg = IniFloat("hands", "weapon_pitch_deg", c.weaponPitchDeg);
    c.meleeTilt = Clampf(IniFloat("hands", "melee_tilt_deg", c.meleeTilt), -60, 90);
    snprintf(c.weaponTilt, sizeof c.weaponTilt, "%s", IniText("hands", "weapon_tilt"));
    c.supportRollDeg = Clampf(IniFloat("hands", "support_hand_roll_deg", c.supportRollDeg), -120, 120);
    c.aimFromController = IniInt("hands", "aim_from_controller", c.aimFromController);
    c.laser = (int)Clampf((float)IniInt("hands", "laser", c.laser), 0, 2);
    c.flashlight = IniInt("hands", "flashlight", c.flashlight) != 0;
    c.throwMinSpeed = Clampf(IniFloat("hands", "throw_min_speed", c.throwMinSpeed), 0.5f, 10);
    c.leftHandThrows = IniInt("hands", "left_hand_throws", c.leftHandThrows);
    c.grenadeHoldS = Clampf(IniFloat("hands", "grenade_hold_s", c.grenadeHoldS), 0.1f, 1.0f);
    c.reachUse = IniInt("hands", "reach_to_use", c.reachUse) != 0;
    c.stimHoldS = Clampf(IniFloat("hands", "stim_hold_s", c.stimHoldS), 0.1f, 2.0f);
    c.stickArrows = IniInt("hands", "stratagem_stick_arrows", c.stickArrows);
    c.stratagemWalk = IniInt("hands", "stratagem_walk", c.stratagemWalk);
    c.arrowHints = IniInt("hands", "stratagem_arrow_hints", c.arrowHints);
    c.panel = IniInt("panel", "enabled", c.panel);
    c.panelWidth = Clampf(IniFloat("panel", "width_m", c.panelWidth), 0.06f, 0.4f);
    c.radarRange = Clampf(IniFloat("panel", "radar_range_m", c.radarRange), 5, 200);
    c.keypadSize = Clampf(IniFloat("panel", "keypad_size_m", c.keypadSize), 0.08f, 0.4f);
    c.padMap = IniInt("panel", "pad_map", c.padMap);
    c.padMapWidth = Clampf(IniFloat("panel", "pad_map_width_m", c.padMapWidth), 0.08f, 0.6f);
    c.frontMapWidth = Clampf(IniFloat("panel", "front_map_width_m", c.frontMapWidth), 0.2f, 1.5f);
    BindsFromIni(IniText);
    BindsLoad();
    char window[32];
    if (c.graphics != GRAPHICS_CUSTOM) snprintf(window, sizeof window, "its level's");
    else if (c.windowWidth > 0) snprintf(window, sizeof window, "%dx%d", c.windowWidth, c.windowHeight > 0 ? c.windowHeight : c.windowWidth);
    else snprintf(window, sizeof window, "native");
    LOG("settings: graphics %s, %s person, %s, frame lock %d, window %s, auto size %d, drive camera %d, turn %s, arm IK %d, controller aim %d, pad map %d",
        GraphicsName(c.graphics), c.firstPerson ? "first" : "third", c.stereo == 1 ? "both eyes drawn by the game" : c.stereo == 2 ? "stereo from the depth" : c.stereo == 3 ? "the eyes drawn by turns" : "mono", c.frameLock, window, c.autoSize, c.driveGameCamera,
        c.turnMode ? "smooth" : "snap", c.armIk, c.aimFromController, c.padMap);
}

/* ---- events ---- */

/* The game's state (HF_STATE_...): the title and the mission preparation (loadout, drop zone) are menus throughout. */
static volatile LONG g_gameState;
/* before the first state event (the title screen is up before the mod starts listening) HellForge's own answer */
uint32_t GameState()
{
    if (g_gameState == 0 && g_hf->size >= offsetof(HfApi, game_state) + sizeof g_hf->game_state && g_hf->game_state)
        return g_hf->game_state(g_mod);
    return (uint32_t)g_gameState;
}
static volatile LONG g_onGround; /* the local Helldiver has landed this mission (and is not down) */
bool LocalOnGround() { return g_onGround != 0; }
static volatile LONG g_down; /* down now (until the next spawn) */
static void StateChanged(HfMod* mod, const HfStateEvent* e, void* user)
{
    InterlockedExchange(&g_gameState, (LONG)e->to);
    InterlockedExchange(&g_onGround, 0); /* a new state: the next landing counts */
    InterlockedExchange(&g_down, 0);
    if (e->from == HF_STATE_MISSION || e->to == HF_STATE_MISSION) StratMissionReset(); /* cooldowns and uses start over */
    LOG("game state %u -> %u", e->from, e->to);
}

/* A stratagem's beacon went off: its cooldown on the hologram starts (strat.cpp) */
static void StratagemWentOff(HfMod* mod, const HfStratagemEvent* e, void* user) { StratActivated(e->type); LabBeacon(e->position); }

/* The local player on the ground (dropped in, reinforced) or down: the hellpod's loadout and drop, and the wait for
 * reinforcement, show as a flat screen (game.cpp). */
static void PlayerSpawned(HfMod* mod, const HfPlayerEvent* e, void* user)
{
    NetBodyPlayer(e->peer, e->entity, e->local != 0);
    if (!e->local) return;
    InterlockedExchange(&g_onGround, 1);
    InterlockedExchange(&g_down, 0);
    LOG("player: the local Helldiver is on the ground (entity %08x)", e->entity);
}
/* Down: the death camera, the wait and the reinforcement's drop show on the flat screen until the next landing. 0.13
 * only listened to HF_ON_PLAYER_DOWN, which never came in the 0.13 session: the deaths after two stims showed the
 * game's death and drop cameras in VR, flat and from far away. The kill of the local Helldiver says it, and the
 * Helldiver going (the held-item check's avatar 0) too. */
bool LocalIsDown() { return g_down != 0; }
static void MarkDown(const char* why)
{
    InterlockedExchange(&g_onGround, 0);
    if (InterlockedExchange(&g_down, 1)) return;
    LOG("player: the local Helldiver is down (%s): the flat screen until it lands again", why);
}
static void PlayerDown(HfMod* mod, const HfPlayerEvent* e, void* user)
{
    if (e->local) MarkDown("the game's player-down event");
}
static void Killed(HfMod* mod, const HfKillEvent* e, void* user)
{
    uint32_t me = BodyAvatarEntity();
    if (me && (e->victim & 0x3FFFFF) == (me & 0x3FFFFF)) MarkDown("killed");
}

/* the local player's mission stats: its kills make the combo (hud.cpp) */
static void StatGrew(HfMod* mod, const HfStatEvent* e, void* user)
{
    if (e->stat == HF_STAT_KILLS) HudKill(e->added, e->total);
}

volatile LONG g_heldChanges;
uint64_t g_heldResource;
uint32_t g_slotEntity[4];
static void WeaponChanged(HfMod* mod, const HfWeaponEvent* e, void* user)
{
    static uint32_t lastAvatar;
    if (e->avatar != lastAvatar)
    {
        /* another Helldiver (reinforced: weapons of its own), or none (gone: down) */
        if (lastAvatar && !e->avatar && GameState() == HF_STATE_MISSION) MarkDown("its Helldiver is gone");
        memset(g_slotEntity, 0, sizeof g_slotEntity);
        lastAvatar = e->avatar;
    }
    if (e->selection >= 1 && e->selection <= 3 && e->entity) g_slotEntity[e->selection] = e->entity;
    BodySetAvatarEntity(e->avatar);
    g_heldEntity = e->entity;
    g_selection = e->selection;
    g_heldResource = e->resource;
    InterlockedIncrement(&g_heldChanges);
    static int logged;
    if (logged < 300 && (e->selection != e->previous_selection || e->entity != e->previous))
    {
        logged++;
        LOG("held: selection %u -> %u (entity %08x, resource %016llx) %s", e->previous_selection, e->selection, e->entity,
            (unsigned long long)e->resource, WeaponsName(e->resource));
    }
}

static void SessionEnd(HfMod* mod, HfEvent event, void* user) { AccessibilityKeysRestore(); }

/* ---- the engine's frame ----
 *
 * The render step (game thread): Tick() sets the camera and everything else just before the engine renders. The frame
 * lock (xr.cpp: one game frame per headset frame, evenly, the head pose taken as late as the frame allows) waits after
 * the game's present when the game presents on this thread, else here, after the render step. */
typedef void (*StepFn)(void* game);
static StepFn g_step;
static void StepDetour(void* game)
{
    Render2Note('B', 0, 0, NULL);
    Tick();
    XrSealFrame(g_hudParts);
    g_step(game);
    XrNoteStepDone();
    if (!XrPacesAtPresent()) XrPaceGame();
}

/* CameraSyncFrustum: hands a camera's field of view to the renderer. The game camera's is the headset's again first
 * (game.cpp CameraBeforeSync): a camera script that sets its own after Tick() - the drop's - would win otherwise. */
static CameraSyncFn g_syncFrustum;
static void SyncFrustumDetour(void* camera)
{
    bool own = CameraBeforeSync(camera);
    g_syncFrustum(camera);
    if (own) CameraAfterSync(camera);
}

/* The body pass: before the main world's scene update (Stingray's slot for gameplay code to change bones). The scene
 * update turns local poses into world poses and hands the moved units to the renderer; the bones the pass sets go
 * through the world-from-local hooks below. */
typedef void (*SceneFn)(void* world, float dt, float xmm2);
static SceneFn g_scene;
static void SceneDetour(void* world, float dt, float xmm2)
{
    bool main = world == g_eng.mainWorld();
    if (main) { BodyPass(); NetBodyPass(); }
    g_scene(world, dt, xmm2);
    if (main) CarryAfterScene();
}

/* helldivers2.exe+0x596600 and +0x596F80: a unit's world matrices from its local poses (in jobs, right after the
 * animation re-applies its local poses). Arguments, from their callers in WorldUpdateScene: the scene graph block (the
 * unit's scene graph +0x10), the local poses (64 bytes a node), the parent list, the world matrices, a context. Just
 * before it runs for the Helldiver, the body pass's rotations go into the local poses - after the animation, before the
 * matrices the renderer draws. */
typedef void (*WorldFromLocalFn)(void* sg, void* local, void* parents, void* world, void* ctx);
static WorldFromLocalFn g_worldFromLocalA, g_worldFromLocalB;
static void WorldFromLocalA(void* sg, void* local, void* parents, void* world, void* ctx)
{
    BodyApplyOverrides(sg, local);
    g_worldFromLocalA(sg, local, parents, world, ctx);
    CarryAfterWorld(sg, world);
}
static void WorldFromLocalB(void* sg, void* local, void* parents, void* world, void* ctx)
{
    BodyApplyOverrides(sg, local);
    g_worldFromLocalB(sg, local, parents, world, ctx);
    CarryAfterWorld(sg, world);
}

#define NEED(field, type, name) g_eng.field = (type)hf_function_(mod, name); if (!g_eng.field) { LOG("engine function %s not found", name); ok = false; }

/* ---- functions HellForge does not map by name in this build ----
 *
 * The Unit functions are the slots of the engine's Unit table (helldivers2.exe+0x27C8F10, or the table it points at).
 * The table is trusted only once its set_local_pose slot (+0x60) holds UnitSetLocalPose, which HellForge maps; then a
 * slot is taken only if it holds the address the SDK documents for that function. Other functions fall back to their
 * documented address when the build matches and the code there starts like a function (padding or a return before). */
static uintptr_t g_exe, g_exeSize, g_unitTable;

static bool InExe(uintptr_t a) { return a >= g_exe && a < g_exe + g_exeSize; }

static void FindUnitTable(uintptr_t setLocalPose)
{
    const uintptr_t at = g_exe + 0x27C8F10;
    uintptr_t slot = 0, base = 0;
    if (!g_hf->read(at + 0x60, &slot, 8) && slot == setLocalPose) g_unitTable = at;
    else if (!g_hf->read(at, &base, 8) && InExe(base) && !g_hf->read(base + 0x60, &slot, 8) && slot == setLocalPose) g_unitTable = base;
    LOG("engine: Unit table %s", g_unitTable ? (g_unitTable == at ? "at +0x27C8F10" : "behind +0x27C8F10") : "not found (its set_local_pose slot did not match)");
}

static void* Resolve(HfMod* mod, const char* name, uintptr_t documented, int slot)
{
    void* f = hf_function_(mod, name);
    if (f) return f;
    uintptr_t want = g_exe + documented;
    if (slot >= 0 && g_unitTable)
    {
        uintptr_t v = 0;
        if (!g_hf->read(g_unitTable + (uintptr_t)slot, &v, 8) && v == want) return (void*)v;
        LOG("engine: %s: the Unit table's +0x%x holds another address; not used", name, slot);
        return NULL;
    }
    uint8_t before = 0;
    if (strcmp(g_hf->build_id(), "25480438") == 0 && (want & 0xF) == 0 && !g_hf->read(want - 1, &before, 1) &&
        (before == 0xCC || before == 0xC3 || before == 0x90))
        return (void*)want;
    LOG("engine: %s not found", name);
    return NULL;
}

static void Start(HfMod* mod, HfEvent event, void* user)
{
    static bool started;
    if (started) return;
    started = true;

    /* The camera needs these four and the render step; the body (first person, arms) the rest. */
    bool ok = true;
    NEED(setLocalPose, SetPoseFn, "UnitSetLocalPose");
    NEED(updateUnit, UpdateUnitFn, "UpdateUnit");
    NEED(unitFromHandle, UnitFromHandleFn, "UnitFromHandle");
    NEED(mainWorld, MainWorldFn, "MainWorld");
    uintptr_t step = (uintptr_t)hf_function_(mod, "EngineRenderStep");
    if (!ok || !step) { LOG("VR off: engine functions missing (another game build?)"); return; }
    size_t size = 0;
    g_exe = g_hf->module_base("helldivers2.exe", &size);
    g_exeSize = size;
    if (g_exe) FindUnitTable((uintptr_t)g_eng.setLocalPose);
    g_eng.alive = (AliveFn)Resolve(mod, "UnitAlive", 0x1FEEB0, 0x720);
    g_eng.worldPose = (WorldPoseFn)Resolve(mod, "UnitWorldPose", 0x1FD220, 0x90);
    g_eng.localPose = (LocalPoseFn)Resolve(mod, "UnitLocalPose", 0x1FC520, 0x18);
    g_eng.node = (NodeFn)Resolve(mod, "UnitNode", 0x1FE5E0, 0x6d8);
    g_eng.hasNode = (HasNodeFn)Resolve(mod, "UnitHasNode", 0x1FE590, 0x6d0);
    g_eng.parent = (ParentFn)Resolve(mod, "UnitSceneGraphParent", 0x2047D0, 0x500);
    g_eng.nodeCount = (CountFn)Resolve(mod, "UnitNumSceneGraphItems", 0x2047B0, 0x4f8);
    g_eng.cameraSyncFrustum = (CameraSyncFn)Resolve(mod, "CameraSyncFrustum", 0x4CFAB0, -1);
    g_eng.cameraSyncRange = (CameraSyncFn)Resolve(mod, "CameraSyncRange", 0x4CFA10, -1);
    bool body = g_eng.worldPose && g_eng.localPose && g_eng.node && g_eng.hasNode && g_eng.parent && g_eng.nodeCount;
    LOG("engine: %s; the camera's field of view %s", body ? "skeleton functions ready (first person, arms)" : "skeleton functions missing; third person only, no arms",
        g_eng.cameraSyncFrustum ? "follows the headset" : "stays the game's");
    if (g_hf->hook_ex(mod, step, (void*)StepDetour, (void**)&g_step, 0)) { LOG("VR off: could not hook the render step"); return; }
    if (g_eng.cameraSyncFrustum && !g_hf->hook_ex(mod, (uintptr_t)g_eng.cameraSyncFrustum, (void*)SyncFrustumDetour, (void**)&g_syncFrustum, 0))
        LOG("engine: hooked CameraSyncFrustum (the headset's field of view holds against the game's camera scripts)");
    void* scene = Resolve(mod, "WorldUpdateScene", 0x1B0B10, -1);
    bool sceneHooked = scene && !g_hf->hook_ex(mod, (uintptr_t)scene, (void*)SceneDetour, (void**)&g_scene, 0);
    void* wflA = Resolve(mod, "SceneWorldFromLocal", 0x596600, -1);
    void* wflB = Resolve(mod, "SceneWorldFromLocalLinked", 0x596F80, -1);
    int hooked = (wflA && !g_hf->hook_ex(mod, (uintptr_t)wflA, (void*)WorldFromLocalA, (void**)&g_worldFromLocalA, 0)) +
        (wflB && !g_hf->hook_ex(mod, (uintptr_t)wflB, (void*)WorldFromLocalB, (void**)&g_worldFromLocalB, 0));
    LOG("engine: hooked the render step; the body pass %s; %d of 2 world-from-local steps (the arms go in there)",
        sceneHooked ? "before the scene update" : "at the render step (WorldUpdateScene not hooked: the arms may not show)", hooked);

    if (g_hf->version >= 11 && hf_on_weapon(mod, WeaponChanged, NULL, 0) == 0) LOG("following the Helldiver's held item");
    NetBodyInit();
    if (hf_on_state(mod, StateChanged, NULL, 0) == 0) LOG("following the game's state");
    if (hf_on_player_spawn(mod, PlayerSpawned, NULL, 0) == 0 && hf_on_player_down(mod, PlayerDown, NULL, 0) == 0)
        LOG("following the local Helldiver's landings");
    if (hf_on_kill(mod, Killed, NULL, 0) == 0) LOG("following kills (the local Helldiver's death: the flat screen until it lands again)");
    if (hf_on_stratagem(mod, StratagemWentOff, NULL, 0) == 0) LOG("following stratagems (their cooldowns on the hologram)");
    if (g_hf->version >= 11 && hf_on_stat(mod, StatGrew, NULL, 0) == 0) LOG("following your kills (the combo on the gun's counter and the arm pad)");
    WeaponsInstall(mod);
    MeleeInstall(mod);
    StimInstall(mod);
    CarryInstall(mod);
    PadTryInstall(mod);
    XrInstallHooks(mod);
    EyesInstall();
    Render2Install();
}

extern "C" HF_MOD_EXPORT int hellforge_mod_init(const HfApi* hf, HfMod* mod)
{
    if (hf->version < 17 || hf->size < offsetof(HfApi, screen_show) + sizeof hf->screen_show) return 1;
    g_hf = hf;
    g_mod = mod;
    FindModDir();
    hf->log(mod, "HD2 VR %s for game build %s; mod folder %ls", HD2VR_VERSION, hf->build_id(), g_modDir);
    LoadSettings();
    GraphicsNoShake();
    OptionsInit();
    LabInit();
    AccessibilityKeysOff();
    /* Windows slows a process whose window is not in front (power throttling, coarse timers) and may leave it so: the
     * 0.10 test ran slower after the window lost the front for a moment. The game opts out for this session. */
    {
        struct { ULONG Version, ControlMask, StateMask; } pt = {1, 0x1 | 0x4, 0}; /* execution speed, timer resolution: never throttled */
        typedef BOOL(WINAPI * SetInfoFn)(HANDLE, int, LPVOID, DWORD);
        SetInfoFn setInfo = (SetInfoFn)(void*)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "SetProcessInformation");
        BOOL ok = setInfo ? setInfo(GetCurrentProcess(), 4 /* ProcessPowerThrottling */, &pt, sizeof pt) : FALSE;
        hf->log(mod, "power: Windows' background throttling %s for the game", ok ? "off" : "could not be turned off");
    }
    hf->on(mod, HF_EVENT_SESSION_END, SessionEnd, NULL);
    return hf->on(mod, HF_EVENT_ENTITIES_READY, Start, NULL);
}
