/* Tick: everything the game thread does each frame, just before the engine renders.
 *
 * World mapping. A local-space (OpenXR) direction v maps to the game as  WorldDir(v) = Rz(yaw) * B(v),  where B is the
 * fixed change of basis (vrmath.h) and yaw the play space's turn (recentering and stick turning change it). A local
 * point p maps to  eye + WorldDir(p - head),  so the hands are exactly where they are relative to the eyes.
 *
 * The eye: first person, over the Helldiver's feet where its standing head is (the body pass); third person, the game's
 * camera; plus the player's lean.
 *
 * The game's own camera (aim, facing, movement direction) is steered after the head with mouse input in a closed loop:
 * each frame the game camera's yaw and pitch are read back, and the mouse moves by error * gain / (degrees per count),
 * the last learnt from how the camera answered. The headset never shows that camera, so a throw can turn it to the
 * hand's direction before the game throws. */
#include "common.h"
#include "draw.h"
#include "grip.h"

/* ---- the game's camera unit ---- */

typedef uintptr_t (*GraphFn)(uintptr_t unit);

static uint32_t g_cameraRef;
static int g_cameraMisses;

static uintptr_t UnitPoses(uintptr_t unit)
{
    uintptr_t table = 0, graph = 0, poses = 0;
    if (unit == 0 || g_hf->read(unit, &table, sizeof table) || g_hf->read(table + 0xE8, &graph, sizeof graph) || graph == 0) return 0;
    uintptr_t sg = ((GraphFn)graph)(unit);
    return sg != 0 && !g_hf->read(sg + 0x20, &poses, sizeof poses) ? poses : 0;
}

static int CameraCount(uintptr_t unit)
{
    uintptr_t table = 0, method = 0;
    if (g_hf->read(unit, &table, sizeof table) || g_hf->read(table + 0x160, &method, sizeof method) || method == 0) return 0;
    return ((int (*)(uintptr_t))method)(unit);
}

static uint32_t FindCamera(uintptr_t world)
{
    uint32_t count = 0;
    uintptr_t units = 0;
    float render[16];
    if (g_hf->read(world + WORLD_UNITS, &count, sizeof count) || g_hf->read(world + WORLD_UNITS + 8, &units, sizeof units) ||
        g_hf->read(world + WORLD_RENDER_POSE, render, sizeof render) || count > 100000 || units == 0) return 0;
    uint32_t best = 0;
    float bestSq = 1.0f;
    for (uint32_t i = 0; i < count; i++)
    {
        uintptr_t unit = 0;
        uint32_t ref = 0;
        if (g_hf->read(units + 8 * (uintptr_t)i, &unit, sizeof unit) || unit == 0 || g_hf->read(unit + 8, &ref, sizeof ref) || ref == 0) continue;
        if (CameraCount(unit) <= 0) continue;
        uintptr_t poses = UnitPoses(unit);
        float pose[12];
        if (poses == 0 || g_hf->read(poses, pose, sizeof pose)) continue;
        float dx = pose[9] - render[12], dy = pose[10] - render[13], dz = pose[11] - render[14];
        float sq = dx * dx + dy * dy + dz * dz;
        if (sq < bestSq) { best = ref; bestSq = sq; }
    }
    return best;
}

/* ---- mapping ---- */

static float g_yaw;
static V3 g_headCenter;
static bool g_recenter = true;
static V3 g_eye, g_head;        /* this frame: the eye in the world, the head in local space */
static bool g_relInit;

static V3 B(V3 v) { return {-v.z, -v.x, v.y}; }
static V3 WorldDir(V3 v)
{
    V3 b = B(v);
    float c = cosf(g_yaw), s = sinf(g_yaw);
    return {b.x * c - b.y * s, b.x * s + b.y * c, b.z};
}
static V3 WorldPoint(V3 local) { return g_eye + WorldDir(local - g_head); }
/* Local space from the world (the inverse of WorldDir / WorldPoint). */
static V3 LocalDir(V3 w)
{
    float c = cosf(-g_yaw), s = sinf(-g_yaw);
    V3 b = {w.x * c - w.y * s, w.x * s + w.y * c, w.z};
    return {-b.y, b.z, -b.x};
}
static V3 LocalPoint(V3 w) { return g_head + LocalDir(w - g_eye); }
static XrPosef MakePose(Q q, V3 p) { return {{q.x, q.y, q.z, q.w}, {p.x, p.y, p.z}}; }
/* A pose at p facing the eye, upright. */
static XrPosef FacingEye(V3 p, V3 eye)
{
    V3 toEye = Norm(eye - p, {0, 0, 1});
    V3 r = Norm(Cross({0, 1, 0}, toEye), {1, 0, 0});
    V3 u = Norm(Cross(toEye, r), {0, 1, 0});
    return MakePose(QFromAxes(r, u, toEye), p);
}

/* ---- mouse loop ----
 *
 * The game shows a mouse move a few frames later (mouse_delay_frames). Steering on the camera as it is now would keep
 * adding moves that are already on their way and overshoot, so the error is taken against where the camera WILL be: its
 * angle now plus the moves still in flight times the gain. The gain (game degrees per count, signed) is measured over
 * 40-frame windows against the moves sent `delay` frames earlier, and locks after four agreeing windows. */

static float g_gainYaw, g_gainPitch;
static float g_prevYaw, g_prevPitch;
static bool g_prevValid;
static int g_histX[64], g_histY[64];   /* moves sent, by frame */
static uint32_t g_histAt;
static int g_winFrames;
static float g_winYaw, g_winPitch;
static int g_flipYaw;
static double g_mousePausedUntil, g_lastPauseLog;
static bool g_menuMode, g_cinema;
static bool g_manualCinema; /* F4: the flat screen by hand */
static bool g_physCrouch;   /* physical crouch pressed the game's crouch */
static bool g_xHolding;     /* X held: the grenade in the left hand */
static bool g_mapHeld;      /* the left trigger alone holds the map in front of you */


static int SumSent(const int* hist, uint32_t from, uint32_t to) /* frames [from, to) */
{
    int s = 0;
    for (uint32_t f = from; f < to; f++) s += hist[f % 64];
    return s;
}

static int g_agree;
static bool g_gainLocked;
static void Learn(float& gain, int& flips, float measured, const char* axis)
{
    if (fabsf(measured) < 0.002f || fabsf(measured) > 2.0f) return;
    bool sameSign = (measured > 0) == (gain > 0);
    if (g_gainLocked)
    {
        if (!sameSign) return;
        float lo = fminf(gain * 0.9f, gain * 1.1f), hi = fmaxf(gain * 0.9f, gain * 1.1f); /* gain is signed */
        gain = Clampf(gain + (measured - gain) * 0.2f, lo, hi);
        return;
    }
    if (!sameSign)
    {
        /* the other way: an inverted mouse - or a camera the game turned itself (a terminal letting go of it). Only a
         * plausible answer, three windows running, flips the sign (the 0.12 lab: the ship's camera swinging back from the
         * war table taught 0.005 the wrong way round, and the steering pushed the camera away from the head for good). */
        g_agree = 0;
        if (fabsf(measured) < 0.01f || ++flips < 3) return;
        gain = measured;
        LOG("mouse: %s answers the other way (inverted?); gain now %.3f deg per count", axis, (double)gain);
    }
    else
    {
        gain += (measured - gain) * 0.3f;
        if (fabsf(measured - gain) < fabsf(gain) * 0.35f && ++g_agree >= 4)
        {
            g_gainLocked = true;
            LOG("mouse: %s gain locked at %.3f deg per count (put mouse_deg_per_count=%.3f in hd2vr.ini to start there)", axis,
                (double)gain, (double)fabsf(gain));
        }
    }
    flips = 0;
    if (fabsf(gain) < 0.008f) gain = gain < 0 ? -0.008f : 0.008f;
}

/* Starts the learning over from mouse_deg_per_count (the camera ran away from the head). */
static void ForgetGain(const char* why)
{
    g_gainYaw = -g_cfg.mouseDegPerCount;
    g_gainLocked = false;
    g_agree = g_flipYaw = 0;
    LOG("mouse: %s; the steering starts over from %.3f deg per count", why, (double)g_gainYaw);
}

/* how far the game's aim is off a gun being turned, for the log */
static double g_trailSum, g_trailSpeed;
static uint32_t g_trailN;
void AimStats()
{
    if (g_trailN > 20) LOG("aim: while the gun turned (%.0f deg a second on average, %u frames) the game's aim was %.1f deg off it", g_trailSpeed / g_trailN, g_trailN, g_trailSum / g_trailN);
    g_trailN = 0;
    g_trailSum = g_trailSpeed = 0;
}

/* gain: how much of the remaining error each frame's move corrects (mouse_gain; a throw turns faster: it waits on it) */
static void LearnAndSteer(float gameYaw, float gamePitch, float wantYaw, float wantPitch, bool steer, float gain)
{
    if (g_gainYaw == 0) { g_gainYaw = -g_cfg.mouseDegPerCount; g_gainPitch = -g_cfg.mouseDegPerCount; }
    const uint32_t delay = (uint32_t)g_cfg.mouseDelayFrames;
    if (g_prevValid)
    {
        g_winYaw += WrapRad(gameYaw - g_prevYaw) / kDeg;
        g_winPitch += (gamePitch - g_prevPitch) / kDeg;
    }
    g_prevYaw = gameYaw;
    g_prevPitch = gamePitch;
    g_prevValid = true;
    /* Only yaw is learnt: the game limits how far it looks up and down, so pitch moves pile up at the limit and taught
     * nonsense. Pitch uses the same mouse, so its gain is yaw's (inverted when invert_pitch). */
    /* no learning in menus and for 2 s after one: terminals turn the camera themselves */
    static double learnFrom;
    if (g_menuMode || g_cinema) learnFrom = NowSeconds() + 2.0;
    static int awayWindows;
    if (++g_winFrames >= 40 && g_histAt >= 40 + delay)
    {
        int sx = SumSent(g_histX, g_histAt - 40 - delay, g_histAt - delay);
        if (abs(sx) > 200 && fabsf(g_winYaw) > 1.0f && NowSeconds() >= learnFrom) Learn(g_gainYaw, g_flipYaw, g_winYaw / sx, "yaw");
        /* steering and still far from the head's yaw two windows running: the gain is wrong - start over */
        bool away = steer && g_cfg.driveGameCamera && !g_menuMode && !g_cinema && NowSeconds() >= learnFrom && NowSeconds() >= g_mousePausedUntil &&
            fabsf(WrapRad(wantYaw - gameYaw)) > 60 * kDeg;
        awayWindows = away ? awayWindows + 1 : 0;
        if (awayWindows >= 3) { ForgetGain("the game's camera stays away from where you look"); awayWindows = 0; }
        /* plenty sent (and delivered: only moves sent to the game in front count) and no turn: a terminal - the steering
         * rests a second so moves do not pile up */
        if (abs(sx) > 2500 && fabsf(g_winYaw) < 0.2f)
        {
            g_mousePausedUntil = NowSeconds() + 1.0;
            if (NowSeconds() - g_lastPauseLog > 30) { LOG("mouse: the game's camera does not turn (a terminal?)"); g_lastPauseLog = NowSeconds(); }
        }
        g_winFrames = 0;
        g_winYaw = g_winPitch = 0;
    }
    g_gainPitch = g_gainYaw * (g_cfg.invertPitch ? -1.0f : 1.0f);
    int dx = 0, dy = 0;
    if (steer && g_cfg.driveGameCamera && !g_menuMode && !g_cinema && NowSeconds() >= g_mousePausedUntil)
    {
        int inX = SumSent(g_histX, g_histAt >= delay ? g_histAt - delay : 0, g_histAt);
        int inY = SumSent(g_histY, g_histAt >= delay ? g_histAt - delay : 0, g_histAt);
        float errYaw = WrapRad(wantYaw - gameYaw) / kDeg - g_gainYaw * inX;
        float errPitch = (Clampf(wantPitch, -60 * kDeg, 60 * kDeg) - gamePitch) / kDeg - g_gainPitch * inY;
        float most = gain > g_cfg.mouseGain ? 900.0f : 500.0f;
        dx = (int)lroundf(Clampf(errYaw * gain / g_gainYaw, -most, most));
        if (g_cfg.steerPitch) dy = (int)lroundf(Clampf(errPitch * gain / g_gainPitch, -most * 0.5f, most * 0.5f));
        if (GameFocused()) InputMouse(dx, dy);
        else dx = dy = 0; /* not delivered: not counted */
    }
    g_histX[g_histAt % 64] = dx;
    g_histY[g_histAt % 64] = dy;
    g_histAt++;
}

/* ---- throws ----
 * The game throws where its camera looks, at its own strength. A throw let go fast enough (throw_min_speed) first turns
 * the game's camera - which the headset never shows - to the hand's direction, then lets the game throw: the grenade or
 * the stratagem ball flies the way the hand threw it. A gentle let-go throws where you look, at once. 0.11 tried to give
 * the thrown item the hand's velocity in the motion manager instead; thrown items are not in it (0.11 log). */
struct ThrowAim { bool active; int how; double until; float yaw, pitch; };
static ThrowAim g_throw;

static void ThrowNow(int how)
{
    if (how == THROW_GRENADE_KEY) InputHold(g_cfg.keyGrenade, false);
    else if (how == THROW_FIRE_HELD) InputHold(g_cfg.keyFire, false); /* held through the wind-up: it leaves now */
    else InputTap(g_cfg.keyFire, 70);
}

void ThrowRelease(V3 v, int how)
{
    float speed = Len(v);
    if (g_throw.active) ThrowNow(g_throw.how); /* one throw at a time */
    g_throw.active = false;
    if (speed < g_cfg.throwMinSpeed || !g_cfg.driveGameCamera)
    {
        LOG("throw: let go at %.1f m/s: where you look", (double)speed);
        ThrowNow(how);
        return;
    }
    g_throw.active = true;
    g_throw.how = how;
    g_throw.until = NowSeconds() + 0.16;
    g_throw.yaw = atan2f(v.y, v.x);
    g_throw.pitch = Clampf(asinf(Clampf(v.z / speed, -1, 1)), -35 * kDeg, 60 * kDeg);
    LOG("throw: let go at %.1f m/s, %.0f deg up: the game's aim turns to the hand's direction first", (double)speed, (double)(g_throw.pitch / kDeg));
}

/* each frame: the throw goes once the game's camera points the hand's way (or 0.16 s have passed) */
static void ThrowTick(float gameYaw, float gamePitch)
{
    if (!g_throw.active) return;
    bool there = fabsf(WrapRad(g_throw.yaw - gameYaw)) < 8 * kDeg && fabsf(g_throw.pitch - gamePitch) < 8 * kDeg;
    if (!there && NowSeconds() < g_throw.until) return;
    ThrowNow(g_throw.how);
    g_throw.active = false;
    LOG("throw: thrown %s", there ? "along the hand's direction" : "(the game's aim did not get there in time)");
}

/* The hands' velocities (world) of the last frames: a throw takes the fastest of the last 0.12 s (the hand slows as it
 * lets go, and the let-go is a frame or two after the peak). */
struct VelRec { V3 v; double at; };
static VelRec g_velHist[2][12];
static int g_velAt[2];
static void NoteVelocity(int hand, V3 world)
{
    g_velHist[hand][g_velAt[hand] % 12] = {world, NowSeconds()};
    g_velAt[hand]++;
}
static V3 PeakVelocity(int hand)
{
    V3 best = {0, 0, 0};
    double now = NowSeconds();
    for (const VelRec& r : g_velHist[hand])
        if (now - r.at < 0.12 && Len(r.v) > Len(best)) best = r.v;
    return best;
}

/* ---- the game camera's field of view and near plane ----
 *
 * A camera keeps its unit's scene graph at +0x18, its near plane at +0x28 and its vertical field of view at +0x34
 * (radians). The camera unit's object is searched (two levels of pointers) for the camera whose +0x18 is the camera
 * unit's own scene graph; then each frame the field of view becomes the headset's and the engine is told
 * (CameraSyncFrustum), so the image fills the headset instead of a window in it. */

static uintptr_t g_cameraObj;
static uint32_t g_cameraTag; /* a camera object's first dword (its type), as the VR camera's: kept while its object is forgotten */
static uintptr_t g_cameraOff, g_cameraInner;   /* where the camera unit keeps it: unit + off, then (inner != ~0) + inner */
static int g_cameraObjTries;
/* No writes into the game - the camera, its object, the Helldiver's bones - until then: for 2 s after the game's state
 * changes or its main world is another, as worlds swap and units go and are made anew in their memory (the flat screen
 * meanwhile). Writes then crashed the game's renderer: 0.17's lab wrote the title world's camera object as the ship came;
 * the 0.21 lab set the ship's Helldiver's bones 48 ms after the ship's world came, in its intro, and crashed (as labs of
 * 0.11-0.17 had in the intro, the moment the body was found). The camera object is forgotten then too and found again
 * after; every frame it must still be the one the live camera unit leads to. */
static double g_cameraHoldUntil;
static uintptr_t g_seenWorld;   /* the main world the last frame saw */
static bool WritesHeld() { return NowSeconds() < g_cameraHoldUntil || (uintptr_t)g_eng.mainWorld() != g_seenWorld; }

static uintptr_t SceneGraph(uintptr_t unit)
{
    uintptr_t table = 0, graph = 0;
    if (!unit || g_hf->read(unit, &table, 8) || g_hf->read(table + 0xE8, &graph, 8) || !graph) return 0;
    return ((GraphFn)graph)(unit);
}

static bool LooksLikeCamera(uintptr_t p, uintptr_t sg)
{
    uintptr_t graph = 0;
    float nearFar[2], fov = 0;
    if (!p || (p & 7) || g_hf->read(p + 0x18, &graph, 8) || graph != sg) return false;
    if (g_hf->read(p + 0x28, nearFar, 8) || g_hf->read(p + 0x34, &fov, 4)) return false;
    return nearFar[0] > 0.0005f && nearFar[0] < 10 && nearFar[1] > nearFar[0] && fov > 0.2f && fov < 3.0f;
}

static uintptr_t FindCameraObject(uintptr_t unit)
{
    uintptr_t sg = SceneGraph(unit);
    if (!sg) return 0;
    for (uintptr_t off = 0; off < 0x1000; off += 8)
    {
        uintptr_t p = 0;
        if (g_hf->read(unit + off, &p, 8) || !p || (p & 7)) continue;
        if (LooksLikeCamera(p, sg)) { LOG("camera: object at unit +0x%llx", (unsigned long long)off); g_cameraOff = off; g_cameraInner = ~(uintptr_t)0; return p; }
        for (uintptr_t inner = 0; inner < 0x40; inner += 8)
        {
            uintptr_t q = 0;
            if (!g_hf->read(p + inner, &q, 8) && LooksLikeCamera(q, sg))
            {
                LOG("camera: object at unit +0x%llx -> +0x%llx", (unsigned long long)off, (unsigned long long)inner);
                g_cameraOff = off;
                g_cameraInner = inner;
                return q;
            }
        }
    }
    return 0;
}

uintptr_t GameCameraObject() { return g_cameraObj; }
/* the VR camera unit's camera object even while it is forgotten (a world just came): through the unit, as last found */
uintptr_t GameVrCameraObject()
{
    if (g_cameraObj) return g_cameraObj;
    void* u = g_cameraRef ? g_eng.unitFromHandle(g_cameraRef) : NULL;
    uintptr_t p = 0;
    if (!u || !g_cameraOff || g_hf->read((uintptr_t)u + g_cameraOff, &p, 8) || !p) return 0;
    if (g_cameraInner != ~(uintptr_t)0 && g_hf->read(p + g_cameraInner, &p, 8)) return 0;
    return p;
}

static float g_gameFov = -1;     /* the game's own field of view, read before the first write */
static float g_lastWrittenFov;

/* The VR camera unit's camera object looked for without writing anything (a film through it in the cinema, where play's
 * ApplyCameraOptics does not run): only reads, twice a second, never while writes are held. */
static void FindCameraQuietly(void* cameraUnit, double now)
{
    static double nextTry;
    if (g_cameraObj || !cameraUnit || now < nextTry || now < g_cameraHoldUntil) return;
    nextTry = now + 0.5;
    g_cameraObj = FindCameraObject((uintptr_t)cameraUnit);
    if (!g_cameraObj) return;
    g_hf->read(g_cameraObj, &g_cameraTag, 4);
    float seen = 0;
    if (!g_hf->read(g_cameraObj + 0x34, &seen, 4) && fabsf(seen - g_lastWrittenFov) > 0.001f) g_gameFov = seen;
}
static bool g_opticsChanged;

/* the cached object still the one the live camera unit leads to, and still a camera */
static bool CameraObjectLive(uintptr_t unit)
{
    uintptr_t p = 0;
    if (!g_cameraObj || !unit || NowSeconds() < g_cameraHoldUntil || g_hf->read(unit + g_cameraOff, &p, 8) || !p) return false;
    if (g_cameraInner != ~(uintptr_t)0 && g_hf->read(p + g_cameraInner, &p, 8)) return false;
    return p == g_cameraObj && LooksLikeCamera(p, SceneGraph(unit));
}

/* The field of view the camera keeps whoever syncs its frustum (radians; 0: the game's own). Tick() writes it before the
 * render step, but a camera script may set its own after that, in the render step itself: the 0.17 test's drop camera
 * set 20 degrees (a telephoto on the pod), and that picture, shown across the headset's 104, looked stretched and turned
 * five times too fast. CameraSyncFrustum, which hands a camera's field of view to the renderer, is hooked (main.cpp):
 * this one's is the headset's again just before it goes. */
static float g_forceFov;
/* What the renderer's copy of the camera gets, when it is not the symmetric view the field of view says: the eye's own reach to each
 * side. The engine knows such a camera: 32 bytes from +0x34, the vertical field of view, the left, right, lower and upper tangent
 * (the left and lower negative), two it adds to the projection, and how to read them - 0 by the field of view, 1 a frustum at the
 * near plane, 2 these tangents (its projection builder, helldivers2.exe+0x4CE830, disassembled in the 0.39 lab). The object itself
 * keeps the symmetric one: the game places its markers with it, on a layer that is shown over both eyes' views (hud.cpp). */
static bool g_forceLop;
static Span g_forceSpan;
static float g_zNear, g_zFar;   /* the camera's near and far planes as last set (0: unknown) */
static int g_syncOverrides;
static float g_syncGameFov;
struct Frustum { float fov, left, right, bottom, top, addX, addY; uint32_t how; };
static Frustum Lopsided(float fov, const Span& s) { return {fov, -s.l, s.r, -s.b, s.t, 0, 0, 2}; }
static Frustum g_syncKept; /* (the object's own, while the renderer's copy is taken) */
static bool g_lopKeep;     /* the eye's reach left in the object until the next frame's optics (lab "lopkeep") */
static bool g_objLop;      /* ... it holds it now; g_syncKept is its own */
void GameLopKeep(bool keep) { g_lopKeep = keep; LOG("lab: the eye's own reach %s", keep ? "kept in the camera object through the frame" : "in the renderer's copy alone"); }
static void ObjOwnBack()
{
    if (g_objLop && g_cameraObj) g_hf->write(g_cameraObj + 0x34, &g_syncKept, sizeof g_syncKept);
    g_objLop = false;
}
/* true: the object holds the eye's own view now, for this one copy; CameraAfterSync puts back what it had */
bool CameraBeforeSync(void* camera)
{
    float want = g_forceFov, now = 0;
    uintptr_t obj = g_cameraObj;
    if (want <= 0 || !obj || (uintptr_t)camera != obj || g_hf->read(obj + 0x34, &now, 4)) return false;
    if (fabsf(now - want) >= 0.001f)
    {
        g_syncOverrides++;
        g_syncGameFov = g_gameFov = now; /* the game's latest own field of view (the menus get it back) */
        g_hf->write(obj + 0x34, &want, 4);
    }
    if (!g_forceLop || (!g_objLop && g_hf->read(obj + 0x34, &g_syncKept, sizeof g_syncKept))) return false;
    Frustum f = Lopsided(want, g_forceSpan);
    return !g_hf->write(obj + 0x34, &f, sizeof f);
}
void CameraAfterSync(void* camera)
{
    if (g_lopKeep) { g_objLop = true; return; }
    g_hf->write((uintptr_t)camera + 0x34, &g_syncKept, sizeof g_syncKept);
}

static void ForgetCameraObject(const char* why)
{
    if (g_cameraObj) LOG("camera: its object forgotten (%s)", why);
    g_cameraObj = 0;
    g_cameraObjTries = 0;
    g_opticsChanged = false;
    g_forceFov = 0;
    g_forceLop = false;
    g_objLop = false;
}

/* Gives the camera back the game's own field of view and near plane (cinema: the menus look as the game draws them). */
static float RestoreCameraOptics()
{
    float fallback = g_cfg.verticalFovDeg * kDeg;
    g_forceFov = 0; /* the game's own from here on, whoever syncs it */
    g_forceLop = false;
    ObjOwnBack();
    if (!g_cameraObj || g_gameFov <= 0) return fallback;
    if (g_opticsChanged && g_cameraRef && CameraObjectLive((uintptr_t)g_eng.unitFromHandle(g_cameraRef)))
    {
        g_hf->write(g_cameraObj + 0x34, &g_gameFov, 4);
        g_eng.cameraSyncFrustum((void*)g_cameraObj);
        g_opticsChanged = false;
    }
    return g_gameFov;
}

/* The vertical field of view that covers the headset's: the eyes' reach up and down, and to the sides (the outer side of
 * each: one picture serves both), with the margin; the picture's shape (window_width x window_height) gives the sides
 * tan(up) * width / height, so a picture narrower than tall (1832x1920) widens it until the sides are covered too. */
static float SymmetricUp(const Span s[2], float aspect)
{
    float up = fmaxf(fmaxf(s[0].b, s[0].t), fmaxf(s[1].b, s[1].t)), side = fmaxf(fmaxf(s[0].l, s[0].r), fmaxf(s[1].l, s[1].r));
    return fmaxf(up, side / fmaxf(aspect, 0.1f));
}
/* How far each eye sees, seen from the head (its displays may be turned outwards, as an Index's are), with the margin a quick turn
 * of the head needs. Both eyes as far up and down as the further: a step between them would show. */
static Span g_reach[2];
static bool g_reachKnown;
static bool EyeReach(const InputState& in, Span s[2])
{
    if (!in.eyesValid) return false;
    float margin = g_cfg.fovMarginDeg * kDeg * 0.5f;
    Q back = QConj(ToQ(in.head.orientation));
    for (int e = 0; e < 2; e++)
    {
        const XrFovf& f = in.eyeFov[e];
        Q turn = QMul(back, ToQ(in.eye[e].orientation));
        Span& o = s[e];
        o = {0, 0, 0, 0};
        for (int c = 0; c < 4; c++)
        {
            V3 d = QRot(turn, V3{tanf(c & 1 ? f.angleRight : f.angleLeft), tanf(c & 2 ? f.angleUp : f.angleDown), -1});
            if (d.z > -0.05f) return false;
            float x = d.x / -d.z, y = d.y / -d.z;
            o.l = fmaxf(o.l, -x); o.r = fmaxf(o.r, x); o.b = fmaxf(o.b, -y); o.t = fmaxf(o.t, y);
        }
        auto wider = [margin](float v) { return tanf(Clampf(atanf(v) + margin, 0.2f, 1.4f)); };
        o = {wider(o.l), wider(o.r), wider(o.b), wider(o.t)};
    }
    s[0].b = s[1].b = fmaxf(s[0].b, s[1].b);
    s[0].t = s[1].t = fmaxf(s[0].t, s[1].t);
    memcpy(g_reach, s, sizeof g_reach);
    if (!g_reachKnown)
    {
        g_reachKnown = true;
        LOG("view: the left eye sees %.0f deg left, %.0f right, %.0f down, %.0f up, the right one %.0f left, %.0f right (with %.0f of margin a side)", (double)(atanf(s[0].l) / kDeg),
            (double)(atanf(s[0].r) / kDeg), (double)(atanf(s[0].b) / kDeg), (double)(atanf(s[0].t) / kDeg), (double)(atanf(s[1].l) / kDeg), (double)(atanf(s[1].r) / kDeg), (double)(margin / kDeg));
    }
    return true;
}
/* what each eye sees of the symmetric picture of that shape that holds both eyes' views (graphics.cpp: the picture's size) */
bool GameTrim(float aspect, float* across, float* down)
{
    *across = *down = 1;
    if (!g_reachKnown || !g_cfg.controlFov) return false;
    float up = SymmetricUp(g_reach, aspect);
    *across = Clampf(fmaxf(g_reach[0].l + g_reach[0].r, g_reach[1].l + g_reach[1].r) / (2 * up * aspect), 0.4f, 1);
    *down = Clampf((g_reach[0].b + g_reach[0].t) / (2 * up), 0.4f, 1);
    return true;
}
/* (the HUD's size on the visor: what it was with the levels' symmetric pictures, whatever the picture's reach now) */
float GameHudAcross() { return g_reachKnown ? SymmetricUp(g_reach, 1832.0f / 1920.0f) * 1832.0f / 1920.0f : 1.28f; }
static float HeadsetFov(const InputState& in)
{
    Span s[2];
    if (!EyeReach(in, s)) memcpy(s, g_reach, sizeof s);
    int fw, fh;
    XrFrameSize(&fw, &fh);
    float aspect = fw > 0 && fh > 0 ? (float)fw / (float)fh : 1.0f;
    return Clampf(2 * atanf(SymmetricUp(s, aspect)), 40 * kDeg, 130 * kDeg);
}

/* Sets the game camera's field of view (and near plane in first person); returns the vertical field of view the frame
 * renders with. own: the one eye's own reach, which the renderer's copy gets (the object stays symmetric). */
static float ApplyCameraOptics(void* cameraUnit, const InputState& in, bool firstPerson, const Span* own = NULL)
{
    g_forceLop = false;
    ObjOwnBack();
    float fallback = g_cfg.verticalFovDeg * kDeg;
    if (!g_cfg.controlFov || !in.eyesValid || !g_eng.cameraSyncFrustum || NowSeconds() < g_cameraHoldUntil) return fallback;
    if (!g_cameraObj && g_cameraObjTries < 5)
    {
        g_cameraObj = FindCameraObject((uintptr_t)cameraUnit);
        if (g_cameraObj) g_hf->read(g_cameraObj, &g_cameraTag, 4);
        if (!g_cameraObj && ++g_cameraObjTries == 5) LOG("camera: its object was not found; the view stays at the game's field of view");
        /* the camera object outlives the game's worlds: what it holds may be the mod's own last write (the 0.17 test's
         * launch read 104), not the game's */
        float seen = 0;
        if (g_cameraObj && !g_hf->read(g_cameraObj + 0x34, &seen, 4) && fabsf(seen - g_lastWrittenFov) > 0.001f)
        {
            g_gameFov = seen;
            LOG("camera: the game's field of view is %.1f deg", (double)(seen / kDeg));
        }
    }
    if (!g_cameraObj) return fallback;
    /* the camera object still the one the live camera unit leads to: a camera made anew (a state change) must not have its
     * old object written to */
    if (!CameraObjectLive((uintptr_t)cameraUnit))
    {
        ForgetCameraObject("the camera unit leads elsewhere now; looking for it again");
        return fallback;
    }
    g_opticsChanged = true;
    /* (the game sets its own field of view here every frame, so this one is written every frame after it: the 0.14 lab
     * dumped the camera object around the write - nothing else in it changes, and the game's TAA works over it) */
    float fov = HeadsetFov(in);
    if (g_hf->write(g_cameraObj + 0x34, &fov, 4)) { ForgetCameraObject("its field of view could not be written"); return fallback; }
    g_forceFov = g_lastWrittenFov = fov;
    if (own) { g_forceLop = true; g_forceSpan = *own; }
    g_eng.cameraSyncFrustum((void*)g_cameraObj); /* (hooked: CameraBeforeSync) */
    static double nextSyncLog;
    if (g_syncOverrides && NowSeconds() >= nextSyncLog)
    {
        static int logs;
        if (logs++ < 30)
            LOG("camera: the game set its own field of view %d times since the last note (last %.0f deg); the headset's %.0f kept", g_syncOverrides,
                (double)(g_syncGameFov / kDeg), (double)(fov / kDeg));
        g_syncOverrides = 0;
        nextSyncLog = NowSeconds() + 10;
    }
    if (g_eng.cameraSyncRange)
    {
        static float gameNear = -1;
        float now = 0;
        if (!g_hf->read(g_cameraObj + 0x28, &now, 4) && gameNear < 0) gameNear = now;
        float want = firstPerson ? g_cfg.nearClip : gameNear;
        if (want > 0 && fabsf(now - want) > 1e-4f) { g_hf->write(g_cameraObj + 0x28, &want, 4); g_eng.cameraSyncRange((void*)g_cameraObj); }
    }
    /* the planes this frame renders with: its depth buffer read in metres (stereo.cpp) */
    float planes[2] = {0, 0};
    if (!g_hf->read(g_cameraObj + 0x28, planes, 8) && planes[0] > 0 && planes[1] >= 0) { g_zNear = planes[0]; g_zFar = planes[1]; }
    return fov;
}

/* ---- keys on the keyboard (game focused) ---- */

/* From the window's own messages: a sandboxed game (HellForge's default) is not told which keys are down when it asks. */
static volatile LONG g_pressed; /* bit n: F(n + 1), since the last frame */
static LRESULT CALLBACK KeyMessage(int code, WPARAM removed, LPARAM message)
{
    const MSG* m = (const MSG*)message;
    if (code >= 0 && (removed & PM_REMOVE) && (m->message == WM_KEYDOWN || m->message == WM_SYSKEYDOWN) && m->wParam >= VK_F1 && m->wParam <= VK_F12 &&
        !(m->lParam & (1 << 30))) /* not a held key's repeat */
        InterlockedOr(&g_pressed, 1 << (m->wParam - VK_F1));
    return CallNextHookEx(NULL, code, removed, message);
}

void GameSetPerson(bool first) { g_cfg.firstPerson = first; g_relInit = false; }
void GameRecenter() { g_recenter = true; }
V3 GameAhead() { return WorldDir({0, 0, -1}); }
V3 GameLocal(V3 world) { return LocalPoint(world); }

static void GameKeys()
{
    static DWORD thread;
    DWORD t = XrGameWindow() ? GetWindowThreadProcessId(XrGameWindow(), NULL) : 0;
    if (t && t != thread)
    {
        thread = t;
        if (!SetWindowsHookExW(WH_GETMESSAGE, KeyMessage, NULL, t)) LOG("keys: the window's messages are not seen (error %lu): no F keys", GetLastError());
    }
    LONG keys = InterlockedExchange(&g_pressed, 0);
    auto pressed = [keys](int vk) { return ((keys >> (vk - VK_F1)) & 1) != 0; };
    static const struct { int vk, option; const char* name; } kKeys[] = {{VK_F1, OPT_HUD, "F1"}, {VK_F2, OPT_WALK, "F2"}, {VK_F3, OPT_GRAPHICS, "F3"},
        {VK_F5, OPT_LOCK, "F5"}, {VK_F6, OPT_3D, "F6"}, {VK_F7, OPT_VIEW, "F7"}};
    for (auto& k : kKeys)
    {
        if (!pressed(k.vk)) continue;
        /* (OFXR Bridge has F7 for itself: it pauses there) */
        if (k.vk == VK_F7 && !strcmp(XrFrameGenName(), "OFXR Bridge")) { LOG("F7: left to OFXR Bridge (the view: game menu, VR settings)"); continue; }
        OptionNext(k.option, k.name);
    }
    if (pressed(VK_F9)) { GameRecenter(); LOG("F9: recenter"); }
    if (pressed(VK_F10)) { g_cfg.cameraOverride = !g_cfg.cameraOverride; LOG("F10: VR control %s", g_cfg.cameraOverride ? "on" : "off"); }
    if (pressed(VK_F11)) XrRequestRetry();
    if (pressed(VK_F12)) { Notice("F12: pictures", "kept beside the log"); Pictures("f12"); }
    if (pressed(VK_F4)) { g_manualCinema = !g_manualCinema; LOG("F4: flat screen %s", g_manualCinema ? "on" : "off"); }
}

/* ---- controller state ---- */

static InputState g_prev;
static bool g_sprint;
static bool g_snapArmed = true, g_pingArmed = true, g_fireHeld, g_itemThrowHeld;
static double g_xDownAt, g_leftThrowUntil;
static int g_zoneOf[2] = {-1, -1};
static double g_aDownAt = -1; /* A went down then (a tap dives; held, the climb key: the jump pack) */
static bool g_aHolding;
static double g_nextStats;

enum { Z_PRIMARY, Z_SECONDARY, Z_SUPPORT, Z_STIM, Z_MAGAZINE, Z_COUNT };
struct Zone { float right, up, forward, radius; const char* name; };
static const Zone kZones[Z_COUNT] = {
    {0.18f, -0.12f, -0.12f, 0.17f, "primary (right shoulder)"},
    {0.22f, -0.65f, 0.00f, 0.18f, "secondary (right hip)"},
    {-0.18f, -0.12f, -0.12f, 0.17f, "support (left shoulder)"},
    {0.00f, -0.22f, 0.06f, 0.10f, "stim (neck)"},
    {-0.20f, -0.60f, 0.05f, 0.18f, "magazines (left hip; RELOAD by hand only)"},
};

static int ZoneAt(V3 hand, V3 head, V3 flatForward)
{
    V3 up = {0, 1, 0};
    V3 right = Norm(Cross(flatForward, up));
    for (int z = 0; z < Z_COUNT; z++)
    {
        if (z == Z_MAGAZINE && !g_cfg.reloadByHand) continue;
        V3 c = head + right * (Lefty() ? -kZones[z].right : kZones[z].right) + up * kZones[z].up + flatForward * kZones[z].forward;
        if (Len(hand - c) < kZones[z].radius) return z;
    }
    return -1;
}

/* Both sticks clicked together: the menu button, for as long as both are down (a tap START, held READY UP, as that button). SteamVR
 * keeps a Touch controller's own menu button for its dashboard (testers on it had to reach for Esc). A click alone waits 70 ms for
 * the other stick's, and comes whole if it was shorter. */
static void SticksAsMenu(InputState& in, double now)
{
    static bool was[2], both;
    static double at[2] = {-1, -1}, until[2] = {-1, -1};
    bool raw[2], fresh = false;
    for (int h = 0; h < 2; h++)
    {
        raw[h] = in.hand[h].stickClick;
        if (raw[h] && !was[h]) { at[h] = now; fresh = true; }
    }
    if (!both && fresh && raw[0] && raw[1] && fabs(at[0] - at[1]) < 0.2) /* (a sprint's click, then the next weapon's, is no menu) */
    {
        both = true;
        static int logs;
        if (logs++ < 10) LOG("menu: both sticks clicked: the menu button");
    }
    if (both)
    {
        in.hand[0].menu |= raw[0] && raw[1];
        in.hand[0].stickClick = in.hand[1].stickClick = false;
        both = raw[0] || raw[1];
    }
    else
        for (int h = 0; h < 2; h++)
        {
            /* (a click shorter than the wait comes after it, as long as it was: never for one frame alone, which the game may not see) */
            if (!raw[h] && was[h] && now - at[h] <= 0.07) until[h] = now + fmax(now - at[h], 0.05);
            in.hand[h].stickClick = raw[h] ? now - at[h] > 0.07 : now < until[h];
        }
    memcpy(was, raw, sizeof was);
}

static bool Rising(float now, float before, float at) { return now >= at && before < at; }

/* ---- the frame ---- */

static float g_game[16];
static uintptr_t g_world;
static void* g_cameraUnit;
/* lab marktest: every 7th frame's camera 3 km up (a frame of empty sky or space), to find which frame a present shows */
static bool MarkThisFrame() { return XrMarkTestActive() && XrNextPushSerial() % 7 == 0; }

/* the camera as the last render step set it: the game's next update places its HUD's markers for that (see Tick) */
static uint32_t g_tickNo, g_camTick;
static XrPosef g_camPose;
static float g_camFov;
static int g_camEye = -1;
static bool g_camMarked, g_camLop;
static Span g_camSpan;
static void SetCamera(const XrPosef& renderPose, bool marked)
{
    g_camTick = g_tickNo; g_camPose = renderPose; g_camMarked = marked; g_camFov = 0; g_camEye = -1; g_camLop = false;
    Q rq = ToQ(renderPose.orientation);
    V3 camPos = WorldPoint(ToV(renderPose.position));
    if (marked) camPos.z += 3000.0f;
    V3 r = WorldDir(QRot(rq, {1, 0, 0})), f = WorldDir(QRot(rq, {0, 0, -1})), u = WorldDir(QRot(rq, {0, 1, 0}));
    float pose[16];
    memcpy(pose, g_game, sizeof pose);
    pose[0] = r.x; pose[1] = r.y; pose[2] = r.z;
    pose[3] = f.x; pose[4] = f.y; pose[5] = f.z;
    pose[6] = u.x; pose[7] = u.y; pose[8] = u.z;
    pose[9] = camPos.x; pose[10] = camPos.y; pose[11] = camPos.z;
    if (marked)
    {
        /* looking straight up from 3 km above: empty space in the middle of the frame */
        pose[0] = 1; pose[1] = 0; pose[2] = 0;
        pose[3] = 0; pose[4] = 0; pose[5] = 1;
        pose[6] = 0; pose[7] = -1; pose[8] = 0;
    }
    g_eng.setLocalPose(g_cameraRef, 0, pose);
    g_eng.updateUnit((void*)g_world, g_cameraUnit);
}

/* Both eyes drawn by the game (eyes.cpp): the VR camera at the left eye, a second camera at the right. */
uint32_t GameCameraUnit() { return g_cameraRef; }
/* another instance of the VR camera's unit: its camera object - one that looks like a camera and starts with the VR
 * camera object's type tag (lab: a unit spawned from the VR camera's resource keeps it at +0x118 -> +0, the VR camera's
 * unit at +0xd0 -> +0x20). No side effects: FindCameraObject also moves where the VR camera's own is looked for. */
uintptr_t GameFindCameraObject(void* unit)
{
    uintptr_t u = (uintptr_t)unit, sg = SceneGraph(u);
    uint32_t tag = 0;
    if (g_cameraObj && !g_hf->read(g_cameraObj, &tag, 4) && tag) g_cameraTag = tag;
    tag = g_cameraTag;
    /* (a world just swapped in - a launch, a cutscene - the VR camera's object is forgotten: its kept type and its unit's object) */
    uintptr_t vr = GameVrCameraObject();
    if (!u || !sg || !tag) return 0;
    for (uintptr_t off = 0; off < 0x1000; off += 8)
    {
        uintptr_t p = 0;
        if (g_hf->read(u + off, &p, 8) || !p || (p & 7)) continue;
        for (uintptr_t inner = 0; inner <= 0x40; inner += 8)
        {
            uintptr_t q = p;
            uint32_t t = 0;
            if (inner < 0x40 && g_hf->read(p + inner, &q, 8)) continue;
            if (q != vr && LooksLikeCamera(q, sg) && !g_hf->read(q, &t, 4) && t == tag) return q;
        }
    }
    return 0;
}

/* an eye: the head moved along its own right by `side` metres */
static XrPosef Beside(XrPosef head, float side)
{
    V3 p = ToV(head.position) + QRot(ToQ(head.orientation), {1, 0, 0}) * side;
    head.position = {p.x, p.y, p.z};
    return head;
}

/* (stereo=3) Aiming down a sight: the eye the gun's line runs back to, a little behind its sight; -1 none. With 4 cm on and 7 off, and a
 * fifth of a second either way, so a gun that only passes the eye changes nothing. */
/* Measured in the 0.39 lab, aiming still (the worst spot's change from a picture to the next, of 255; frames a second):
 *   by turns 96 / 70 (41) - the aiming eye 2 of 3: 68 / 49 (41) - every frame: 17 / 1 (42), but the other eye made from it alone, its gun
 *   hollow, the lens's black beside it - both eyes: 1 / 1 (30). So both eyes, for as long as the gun is up: the frame rate of 3D on. */
static int g_aimPolicy = -1; /* lab "aimeyes": 0 by turns as ever, 1 that eye two frames of three, 2 that eye every frame, 3 both eyes; -1 hd2vr.ini's */
void GameAimPolicy(int p) { g_aimPolicy = p; LOG("lab: aiming in fast 3D: %s", p == 0 ? "by turns" : p == 1 ? "the aiming eye two frames of three" : p == 2 ? "the aiming eye every frame" : "both eyes drawn"); }
static int AimingEye(V3 head, V3 right, float half, double now)
{
    static int eye = -1, want = -1;
    static double since;
    GunPoints g;
    int seen = -1;
    float best = eye >= 0 ? 0.07f : 0.04f;
    if (WeaponsGunPoints(&g) && g.haveRoot && g.haveMuzzle && !WeaponsHeld().melee)
    {
        V3 from = g.haveSight ? g.sight : g.root, fwd = Norm(g.muzzle - from, g.fwd);
        for (int e = 0; e < 2; e++)
        {
            V3 d = head + right * (e ? half : -half) - from;
            float along = Dot(d, fwd), off = Len(d - fwd * along);
            if (along < 0.03f && along > -0.6f && off < best) { best = off; seen = e; }
        }
    }
    if (seen != want) { want = seen; since = now; }
    if (want != eye && now - since > 0.2)
    {
        eye = want;
        static int logs;
        if (logs++ < 20) LOG("eyes: by turns: %s", eye < 0 ? "no longer aiming" : eye ? "aiming with the right eye" : "aiming with the left eye");
    }
    return eye;
}

/* The second camera (eyes.cpp) at that eye, with the VR camera's field of view and planes (fov, nearZ > 0: its own) - set
 * before the world's update, as the VR camera's own pose is (the renderer draws from its copy of a camera, synced then). */
static void PlaceRightCamera(uint32_t unit, uintptr_t camera, const XrPosef& eye, float fov = 0, float nearZ = 0, uintptr_t opticsFrom = 0, uintptr_t inWorld = 0,
                             const Span* own = NULL)
{
    uintptr_t world = inWorld ? inWorld : g_world;
    void* u = unit ? g_eng.unitFromHandle(unit) : NULL;
    /* its planes: the VR camera's - or in a scene, the scene camera's own (a launch's far plane is not a ship's) */
    uintptr_t from = opticsFrom ? opticsFrom : g_cameraObj;
    if (!u || !camera || !from || !world) return;
    Q rq = ToQ(eye.orientation);
    V3 camPos = WorldPoint(ToV(eye.position));
    V3 r = WorldDir(QRot(rq, {1, 0, 0})), f = WorldDir(QRot(rq, {0, 0, -1})), up = WorldDir(QRot(rq, {0, 1, 0}));
    float pose[16];
    memcpy(pose, g_game, sizeof pose);
    pose[0] = r.x; pose[1] = r.y; pose[2] = r.z;
    pose[3] = f.x; pose[4] = f.y; pose[5] = f.z;
    pose[6] = up.x; pose[7] = up.y; pose[8] = up.z;
    pose[9] = camPos.x; pose[10] = camPos.y; pose[11] = camPos.z;
    g_eng.setLocalPose(unit, 0, pose);
    g_eng.updateUnit((void*)world, u);
    float optics[4];
    if (!g_hf->read(from + 0x28, optics, 16))
    {
        if (nearZ > 0) optics[0] = nearZ;
        if (fov > 0) optics[3] = fov;
        Frustum f = {optics[3], 0, 1, 0, 1, 0, 0, 0};
        if (own) f = Lopsided(optics[3], *own);
        g_hf->write(camera + 0x28, optics, 12);
        g_hf->write(camera + 0x34, &f, sizeof f);
        if (g_eng.cameraSyncFrustum) g_eng.cameraSyncFrustum((void*)camera);
        if (g_eng.cameraSyncRange) g_eng.cameraSyncRange((void*)camera);
    }
}

static PushInfo Push(const InputState& in, bool marked)
{
    PushInfo p;
    p.base = in.predBase;
    p.marked = marked;
    p.zNear = g_zNear;
    p.zFar = g_zFar;
    return p;
}

/* ---- cinema (menus and terminals) ---- */

static XrPosef g_cinemaScreen;
/* A menu opened in play - the war table, the loadout, the armory: its screen stands in the ship around you, drawn from your
 * head as in play (menu_in_world; eyes.cpp, the second camera), your body with it. The game's camera goes where the menu takes
 * it; your eye stays where it was. Not the game's own menu (presenter 1) unless asked for: its options make the game's textures
 * anew without a word, and two views were never drawn over that. */
static bool g_menuAround;        /* so this frame */
static V3 g_menuEye;             /* the eye's anchor (world) */
static bool g_menuEyeOk;
static uint32_t g_menuFrames, g_menuInWorld, g_menuBody; /* (the log) */
static V3 g_lastAnchor;          /* play's last */
static double g_lastFirstPerson = -10;

/* How the menus are worked: 1 the virtual gamepad (the game reads XInput), 2 the sticks as a mouse. */
static int MenuInputMode()
{
    if (g_cfg.menuInput == 0) return PadPolled() ? 1 : 2;
    return g_cfg.menuInput;
}

static int16_t PadAxis(float v) { return (int16_t)(Clampf(v, -1, 1) * 32767.0f); }

/* ---- walking ----
 *
 * The game walks as its own camera points, and that follows the gun while one is out (below: the game's camera, steered).
 * walk_direction (F2) can say where you look or where the left hand points instead: the stick is turned by the angle
 * between. Through the virtual pad's stick any angle goes, and half a push walks slowly; W A S D know eight. */
static V3 g_walk;            /* the left stick, turned: x right, y ahead, as the game's camera sees it */
static bool g_straight;      /* the stick as it is, through the keys: in a mech */
bool g_emoteWheel, g_commandWheel;
static float g_commandX, g_commandY; /* its pick: the right stick, or the left hand moved that way */
/* a wheel or the gun's switches have the right stick */
static bool StickTaken() { return g_emoteWheel || g_commandWheel || SwitchesOn(); }
static bool g_canEmote;     /* in a mission, on foot and free (the wheel during a launch on the ship crashed the game) */
static double g_emoteUntil; /* an emote is playing: the arms are the game's animation's (you see your Helldiver salute) */
static double g_walkAt = -1;
static void TurnStick(const HandState& L, float gameYaw, V3 view, double now)
{
    V3 way = view;
    if (g_cfg.walkDirection == WALK_HAND && L.valid)
    {
        V3 hand = WorldDir(QRot(ToQ(L.aim.orientation), {0, 0, -1}));
        if (fabsf(hand.z) < 0.94f) way = hand; /* (straight up or down it points nowhere) */
    }
    float d = g_cfg.walkDirection == WALK_GUN || g_straight ? 0 : WrapRad(atan2f(way.y, way.x) - gameYaw), c = cosf(d), s = sinf(d);
    g_walk = {L.stick.x * c - L.stick.y * s, L.stick.y * c + L.stick.x * s, 0};
    g_walkAt = now;
}
static void WalkKeys(bool walk)
{
    /* the nearest of eight directions; the one gone in is kept until the stick is well into the next */
    static int dir = -1;
    static const struct { int x, y; } kDirs[8] = {{1, 0}, {1, 1}, {0, 1}, {-1, 1}, {-1, 0}, {-1, -1}, {0, -1}, {1, -1}};
    float mag = sqrtf(g_walk.x * g_walk.x + g_walk.y * g_walk.y), a = atan2f(g_walk.y, g_walk.x);
    if (!walk || mag < 0.4f) dir = -1;
    else if (dir < 0 || fabsf(WrapRad(a - (float)dir * 45 * kDeg)) > 28 * kDeg) dir = ((int)lroundf(a / (45 * kDeg)) + 8) % 8;
    int x = dir < 0 ? 0 : kDirs[dir].x, y = dir < 0 ? 0 : kDirs[dir].y;
    InputHold(g_cfg.keyForward, y > 0);
    InputHold(g_cfg.keyBack, y < 0);
    InputHold(g_cfg.keyRight, x > 0);
    InputHold(g_cfg.keyLeft, x < 0);
}

/* a car's pedals and wheel: through the virtual pad, as far as they are pressed and turned (FeedPad); without it W S A D, the
 * wheel held for as much of the time as it is turned */
static Drive g_drive;
static double g_driveAt = -10;
static void DriveCar(const InputState& in, bool pad, double now)
{
    static float due;
    Drive d = g_drive = RideDrive(in, Norm(LocalDir({g_ride.rot.r[0].x, g_ride.rot.r[0].y, 0}), {1, 0, 0}), now);
    g_driveAt = now;
    due = fabsf(d.steer) < 0.06f ? 0 : due + fabsf(d.steer);
    bool turn = due >= 1;
    if (turn) due -= 1;
    InputHold(g_cfg.keyForward, !pad && d.gas > 0.25f);
    InputHold(g_cfg.keyBack, !pad && d.brake > 0.25f);
    InputHold(g_cfg.keyRight, !pad && turn && d.steer > 0);
    InputHold(g_cfg.keyLeft, !pad && turn && d.steer < 0);
}

/* the controllers as an Xbox pad in menus; outside them START, the left stick while the stratagem menu is open (the
 * keyboard's W A S D are code arrows then - the mod sends the arrow keys, but the game reads W A S D too - so the walk
 * goes through the pad's stick, as a gamepad player walks while entering a code: stratagem_walk), and in interaction
 * mode what terminal.cpp says */
/* The war table by hand (0.35.1): its globe is a hologram before you (the game's own, the one its pointer and its operations
 * are on, which the pad's left stick turns: the 0.35.1 lab). Close a grip and move the hand, and the globe's face goes with it,
 * as a real globe's would - the stick against the hand's way across the game's view, as fast as the hand goes. A quick
 * squeeze without a move is still the pad's bumper (the next or the last mission); the right trigger takes what is under the
 * game's pointer (A). The user, of 0.35: "continue work on the war table so it works as an interaction instead of a
 * floating window". */
static struct TableHandState { bool on, hold; float lx, ly; double tapUntil[2]; } g_tableHand;
static void TableHand(const InputState& in, bool table, V3 camRightLocal, V3 camUpLocal, double now, float dt)
{
    static bool down[2], dragging[2];
    static double downAt[2];
    static V3 from[2], last[2];
    static float vx, vy;
    static int logs;
    g_tableHand.on = table;
    if (!table)
    {
        down[0] = down[1] = dragging[0] = dragging[1] = false;
        vx = vy = 0;
        g_tableHand.hold = false;
        g_tableHand.lx = g_tableHand.ly = 0;
        return;
    }
    float mx = 0, my = 0;
    int moving = 0;
    for (int h = 0; h < 2; h++)
    {
        const HandState& s = in.hand[h];
        V3 p = ToV(s.grip.position);
        bool closed = s.valid && s.squeeze > (down[h] ? 0.35f : 0.6f);
        if (closed && !down[h])
        {
            down[h] = true;
            downAt[h] = now;
            from[h] = last[h] = p;
            dragging[h] = false;
        }
        else if (!closed && down[h])
        {
            if (!dragging[h] && now - downAt[h] < 0.35) g_tableHand.tapUntil[h] = now + 0.1; /* (the bumper) */
            down[h] = dragging[h] = false;
        }
        if (!down[h]) continue;
        if (!dragging[h] && Len(p - from[h]) > 0.03f)
        {
            dragging[h] = true;
            XrHaptic(h, 0.2f, 0.02f);
            if (logs++ < 20) LOG("war table: the %s hand turns the globe", h ? "right" : "left");
        }
        if (dragging[h] && dt > 0)
        {
            V3 v = (p - last[h]) * (1.0f / dt);
            mx += Dot(v, camRightLocal);
            my += Dot(v, camUpLocal);
            moving++;
        }
        last[h] = p;
    }
    float k = 1 - expf(-dt * 12);
    vx += ((moving ? -mx / moving : 0) - vx) * k;
    vy += ((moving ? -my / moving : 0) - vy) * k;
    g_tableHand.hold = down[0] || down[1];
    g_tableHand.lx = Clampf(vx * 2.2f, -1, 1);
    g_tableHand.ly = Clampf(vy * 2.2f, -1, 1);
}

static InputState Physical(const InputState& in);
static void FeedPad(const InputState& hands, bool menus)
{
    const InputState in = menus ? Physical(hands) : hands;
    const HandState& L = in.hand[0];
    const HandState& R = in.hand[1];
    PadState p;
    /* the menu button: START - in menus as it is let go (a tap), and held there 0.4 s one tap of the pad's View button,
     * which readies you up on the loadout screen (held, View opens the chat). Held from play into the menu it opened, it is neither until pressed again. */
    {
        static double since = -1, startUntil;
        static bool stale;
        double now = NowSeconds();
        /* In play a tap is START as it is let go. The emote wheel is a gesture, as you would signal your squad: the left
         * hand raised over your head and its grip closed (the left trigger up: not a stratagem). The pad's D-pad left is
         * held, the right stick picks one (a gamepad player's own way); it shuts 0.2 s after the pick, when the grip
         * opens, or after 4 s. (0.31 held the menu button and 0.32 tapped it twice: both are Virtual Desktop's own, which
         * showed the desktop.) */
        static double playSince = -1, playStartUntil, wheelSince = -1, pickedAt = -1;
        static float squeezeWas;
        if (!menus)
        {
            if (L.menu && playSince < 0) playSince = now;
            else if (!L.menu && playSince >= 0)
            {
                if (now - playSince <= 0.45) playStartUntil = now + 0.12;
                playSince = -1;
            }
            V3 head = ToV(in.head.position), hand = ToV(L.grip.position);
            float aside = sqrtf((hand.x - head.x) * (hand.x - head.x) + (hand.z - head.z) * (hand.z - head.z));
            bool raised = in.valid && L.valid && hand.y > head.y + 0.08f && aside < 0.5f && L.trigger < 0.4f;
            if (wheelSince < 0 && g_canEmote && raised && L.squeeze >= 0.6f && squeezeWas < 0.6f)
            {
                wheelSince = now; pickedAt = -1;
                XrHaptic(0, 0.35f, 0.05f);
                LOG("emote: the wheel open (the left hand raised, its grip closed)");
            }
            squeezeWas = L.squeeze;
            if (wheelSince >= 0)
            {
                if (pickedAt < 0 && R.stick.x * R.stick.x + R.stick.y * R.stick.y > 0.36f && g_emoteUntil < now)
                {
                    pickedAt = now; g_emoteUntil = now + 3.0;
                    XrHaptic(1, 0.3f, 0.04f);
                    LOG("emote: picked");
                }
                bool let = pickedAt < 0 && L.squeeze < 0.35f;
                if (!g_canEmote || now - wheelSince > 4.0 || let || (pickedAt >= 0 && now - pickedAt > 0.2)) wheelSince = -1;
            }
            g_emoteWheel = wheelSince >= 0;
            if (now < playStartUntil) p.buttons |= PAD_START;
            if (g_emoteWheel) { p.buttons |= PAD_DLEFT; p.rx = PadAxis(R.stick.x); p.ry = PadAxis(R.stick.y); }
            if (g_commandWheel) { p.buttons |= PAD_RB; p.rx = PadAxis(g_commandX); p.ry = PadAxis(g_commandY); }
            stale = L.menu; /* (a menu that opens while it is held: neither START nor READY UP until it is pressed again) */
            since = -1;
        }
        else if (L.menu)
        {
            g_emoteWheel = false; wheelSince = -1;
            if (since < 0) since = now;
            if (!stale && now - since > 0.4 && now - since < 0.55) p.buttons |= PAD_BACK;
        }
        else
        {
            g_emoteWheel = false; wheelSince = -1;
            if (since >= 0 && !stale && now - since <= 0.4) startUntil = now + 0.12;
            since = -1;
            stale = false;
        }
        if (menus && now < startUntil) p.buttons |= PAD_START;
    }
    if (!menus && (RideSeatPad() || (StratOpen() ? g_cfg.stratagemWalk : g_cfg.walkStick && !g_straight)))
    {
        bool turned = NowSeconds() - g_walkAt < 0.25 && !RideSeatPad(); /* (a big vehicle's wheel: the stick as it is, to steer) */
        p.lx = PadAxis(turned ? g_walk.x : L.stick.x);
        p.ly = PadAxis(turned ? g_walk.y : L.stick.y);
    }
    if (!menus && NowSeconds() - g_driveAt < 0.15)
    {
        p.lx = PadAxis(g_drive.steer); p.ly = 0;
        p.rt = (uint8_t)(Clampf(g_drive.gas, 0, 1) * 255);
        p.lt = (uint8_t)(Clampf(g_drive.brake, 0, 1) * 255);
    }
    if (!menus && RideSeatPad() && NowSeconds() - g_driveAt >= 0.15)
    {
        p.rt = (uint8_t)(Clampf(R.trigger, 0, 1) * 255);
        p.lt = (uint8_t)(Clampf(L.trigger, 0, 1) * 255);
    }
    if (!menus) TerminalPad(&p);
    if (menus)
    {
        p.lx = PadAxis(L.stick.x); p.ly = PadAxis(L.stick.y);
        p.rx = PadAxis(R.stick.x); p.ry = PadAxis(R.stick.y);
        p.lt = (uint8_t)(Clampf(L.trigger, 0, 1) * 255);
        p.rt = (uint8_t)(Clampf(R.trigger, 0, 1) * 255);
        if (R.button1) p.buttons |= PAD_A;
        if (R.button2) p.buttons |= PAD_B;
        if (L.button1) p.buttons |= PAD_X;
        if (L.button2) p.buttons |= PAD_Y;
        if (L.squeeze > 0.6f) p.buttons |= PAD_LB;
        if (R.squeeze > 0.6f) p.buttons |= PAD_RB;
        if (L.stickClick) p.buttons |= PAD_LS;
        if (R.stickClick) p.buttons |= PAD_RS;
        if (g_tableHand.on)
        {
            double now = NowSeconds();
            p.buttons &= (WORD)~(PAD_LB | PAD_RB); /* (a closed hand turns the globe: the bumpers only by a quick squeeze - the lab's first
                                                    * frame of a grab went on as RB, and the difficulty went up) */
            if (now < g_tableHand.tapUntil[0]) p.buttons |= PAD_LB;
            if (now < g_tableHand.tapUntil[1]) p.buttons |= PAD_RB;
            if (fabsf(g_tableHand.lx) + fabsf(g_tableHand.ly) > 0.04f) { p.lx = PadAxis(g_tableHand.lx); p.ly = PadAxis(g_tableHand.ly); }
            if (R.trigger > 0.6f) p.buttons |= PAD_A;
        }
        if (GameState() == HF_STATE_TITLE && GraphicsSettling(NowSeconds())) p.buttons = 0;
    }
    if (!menus) p.buttons |= PadButtons();
    LabPad(&p);
    PadSet(p);
}

/* The game's cursor to a point of its window (absolute mouse moves on the virtual desktop). */
static void CursorTo(HWND window, int x, int y)
{
    if (!GameFocused()) return;
    POINT p = {x, y};
    ClientToScreen(window, &p);
    int vx = GetSystemMetrics(SM_XVIRTUALSCREEN), vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN), vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    INPUT in = {};
    in.type = INPUT_MOUSE;
    in.mi.dx = (LONG)((p.x - vx) * 65535.0 / (vw > 1 ? vw - 1 : 1));
    in.mi.dy = (LONG)((p.y - vy) * 65535.0 / (vh > 1 ? vh - 1 : 1));
    in.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
    SendInput(1, &in, sizeof in);
}

void LabCursorTo(int x, int y) { CursorTo(XrGameWindow(), x, y); } /* (lab: cursorabs) */
void LabTurn(float degrees) { g_yaw = WrapRad(g_yaw + degrees * kDeg); LOG("lab: turned %.0f deg", (double)degrees); }

/* lab: unitsnear <metres> - the main world's units within that of the game's camera's place: their resource, root place and
 * scale, node count (the war table research: which is the hologram, where, how big) */
void LabUnitsNear(float r)
{
    uintptr_t world = (uintptr_t)g_eng.mainWorld();
    uint32_t count = 0;
    uintptr_t units = 0;
    void* cam = g_cameraRef ? g_eng.unitFromHandle(g_cameraRef) : NULL;
    uintptr_t poses = cam ? UnitPoses((uintptr_t)cam) : 0;
    float game[12];
    if (!world || !poses || g_hf->read(poses, game, sizeof game) || g_hf->read(world + WORLD_UNITS, &count, 4) || g_hf->read(world + WORLD_UNITS + 8, &units, 8) ||
        !units || count > 100000) { LOG("lab: unitsnear: no world or camera"); return; }
    V3 at = {game[9], game[10], game[11]};
    HfFn_UnitResourceName name = hf_fn_UnitResourceName(g_mod);
    if (!name) name = (HfFn_UnitResourceName)(g_hf->module_base("helldivers2.exe", NULL) + 0x1FC120);
    LOG("lab: unitsnear %.1f m of the game's camera at %.2f %.2f %.2f (facing %.2f %.2f %.2f); %u units", (double)r, (double)at.x, (double)at.y, (double)at.z,
        (double)game[3], (double)game[4], (double)game[5], count);
    int shown = 0;
    for (uint32_t i = 0; i < count && shown < 80; i++)
    {
        uintptr_t unit = 0, table = 0, graph = 0, sg = 0, mats = 0;
        uint32_t ref = 0;
        int32_t nodes = 0;
        float m[16];
        if (g_hf->read(units + 8 * (uintptr_t)i, &unit, 8) || !unit || g_hf->read(unit + 8, &ref, 4) || !ref) continue;
        if (g_hf->read(unit, &table, 8) || g_hf->read(table + 0xE8, &graph, 8) || !graph || !(sg = ((GraphFn)graph)(unit))) continue;
        if (g_hf->read(sg + 0x28, &mats, 8) || !mats || g_hf->read(mats, m, 64)) continue;
        g_hf->read(sg + 0x10, &nodes, 4);
        V3 p = {m[12], m[13], m[14]};
        if (Len(p - at) > r) continue;
        float sx = Len({m[0], m[1], m[2]}), sy = Len({m[4], m[5], m[6]}), sz = Len({m[8], m[9], m[10]});
        uint64_t res = name((uint32_t)ref);
        LOG("lab: unit %08x %016llx at %.2f %.2f %.2f (%.2f m off), scale %.2f %.2f %.2f, cameras %d, nodes %d", ref, (unsigned long long)res, (double)p.x, (double)p.y,
            (double)p.z, (double)Len(p - at), (double)sx, (double)sy, (double)sz, CameraCount(unit), nodes);
        shown++;
    }
}

/* The flat screen's width as xr.cpp is told it (cinema_width; the war table's sheet and the loading console are smaller) */
static float g_cinemaW;
static float CinemaWidth() { return g_cinemaW > 0 ? g_cinemaW : g_cfg.cinemaWidth; }
static bool g_warTable; /* the war table in the ship: the eye on the Helldiver's own head, the game's cards a sheet over it (below) */
/* ... the sheet: how far ahead of the eyes and below them it stands as the table opens, and its width (as a 16:9 screen's) */
static float g_sheetAhead = 0.72f, g_sheetBelow = 0.38f, g_sheetWidth = 1.0f; /* (the 0.37 lab: the cards under the globe, on the table) */
static bool g_sheetMoved;
void LabSheet(float ahead, float below, float width)
{
    g_sheetAhead = ahead; g_sheetBelow = below; g_sheetWidth = width; g_sheetMoved = true;
    LOG("lab: the war table's sheet %.2f m ahead, %.2f m below the eyes, %.2f wide", (double)ahead, (double)below, (double)width);
}
static bool g_sceneMode;    /* a scene of the game's own camera shown around you: nothing of the Helldiver's is written */
static bool g_sceneAligned; /* ... your ahead turned to the scene camera's as it began */

/* The flat screen stands cinema_distance in front of the head, level, facing it. */
static void ScreenAhead(V3 hp, V3 fwd)
{
    V3 f = Norm({fwd.x, 0, fwd.z}, {0, 0, -1});
    g_cinemaW = 0;
    g_cinemaScreen = MakePose(QAxisAngle({0, 1, 0}, atan2f(-f.x, -f.z)), hp + f * g_cfg.cinemaDistance);
    XrSetCinema(g_cinemaScreen, g_cfg.cinemaWidth);
}
static void EnterCinema(const InputState& in, const char* why)
{
    ScreenAhead(ToV(in.head.position), QRot(ToQ(in.head.orientation), {0, 0, -1}));
    g_cinema = true;
    g_menuEye = g_lastAnchor;
    g_menuEyeOk = NowSeconds() - g_lastFirstPerson < 1.5;
    LOG("cinema: on (%s)", why);
}

/* The flat screen in the dark faces you wherever your head goes (seen from aside or from below its picture was skewed), and comes
 * along once you have looked away from it for a moment. The one that stands in the ship stays where it is. */
static void CinemaFollow(V3 hp, V3 headFwd, double now, float dt)
{
    static double lookedAt;
    static bool comes;
    V3 c = ToV(g_cinemaScreen.position), ahead = Norm({headFwd.x, 0, headFwd.z}, {0, 0, -1}), to = hp + ahead * g_cfg.cinemaDistance;
    float off = Dot(headFwd, Norm(c - hp, headFwd)), away = fabsf(Len(c - hp) - g_cfg.cinemaDistance);
    if (off > 0.8f && away < 0.7f) lookedAt = now;
    if (now - lookedAt > 0.6) comes = true;
    if (comes) c = Lerp(c, to, 1 - expf(-dt * 5));
    if (Len(to - c) < 0.08f) { comes = false; lookedAt = now; }
    g_cinemaScreen = FacingEye(c, hp);
    XrSetCinema(g_cinemaScreen, CinemaWidth());
}

/* While the game loads (the title, the launch, a world swapped in, the flight home) the mod's space is all around and the game's
 * picture is a console below your eyes, not a cinema screen: it comes along as you turn well away. */
static void ConsoleFollow(V3 hp, V3 headFwd, float dt, bool begin)
{
    static V3 ahead = {0, 0, -1};
    V3 flat = Norm({headFwd.x, 0, headFwd.z}, ahead);
    if (begin || Dot(flat, ahead) < 0.5f) ahead = begin ? flat : Norm(Lerp(ahead, flat, 1 - expf(-dt * 3)), flat);
    g_cinemaScreen = FacingEye(hp + ahead * 0.95f + V3{0, -0.42f, 0}, hp);
    XrSetCinema(g_cinemaScreen, CinemaWidth());
}

/* the flat screen's size, metres (as xr.cpp draws it) */
static void CinemaSize(float* w, float* h)
{
    int fw, fh;
    XrFrameSize(&fw, &fh);
    float aspect = fw > 0 && fh > 0 ? (float)fw / (float)fh : 1;
    *w = CinemaWidth() * sqrtf(aspect * 9.0f / 16.0f);
    *h = *w / aspect;
}

/* The sticks as a mouse (menus, when the game does not read a gamepad): the left stick moves the cursor, kept inside
 * the window so a click can never land on another program. */
static float g_vcx = -1, g_vcy = -1;
static void StickCursor(const HandState& L, double dt)
{
    HWND window = XrGameWindow();
    RECT rc;
    if (!window || !GetClientRect(window, &rc) || rc.right <= 0 || rc.bottom <= 0) return;
    if (g_vcx < 0) { g_vcx = rc.right * 0.5f; g_vcy = rc.bottom * 0.5f; }
    float x = L.stick.x, y = L.stick.y, m = sqrtf(x * x + y * y);
    if (m < 0.15f) return;
    float speed = 1100.0f * m * m * (float)Clampf((float)dt, 0.001f, 0.1f); /* px a second at full tilt: 1100 */
    g_vcx = Clampf(g_vcx + x / m * speed, 2, (float)rc.right - 3);
    g_vcy = Clampf(g_vcy - y / m * speed, 2, (float)rc.bottom - 3);
    CursorTo(window, (int)g_vcx, (int)g_vcy);
}

/* ---- the game window's size (the render resolution) ---- */

/* In VR the window is window_width x window_height (an eye's shape: square, or a panel's such as 1832x1920; it may reach
 * past the screen's edge; the view keeps the headset's field of view up and down, the sides follow the shape), and the
 * menus' flat screen shows that same window. Never smaller than the window the game started with, either way: with
 * DLSS on, the game draws its world as grey static in any smaller window (0.16's lab, started at 1440x1440 - its
 * settings' screen_resolution: 1440x1440, 1600x1601 and 1700x1600 drew; 1424x1424, 1800x1424, 1424x1800 and 1729x973
 * did not). That was 0.15's grey war table, loadout and hellpod: menus had the largest 16:9 window that fit the screen.
 * That window stays for menu_input=2 alone (the sticks as a mouse): Windows keeps the cursor on the screen, and the
 * bottom of the tall VR window is out of its reach. The virtual pad needs no cursor. */
static bool g_windowForCinema;
static int g_startW, g_startH, g_startSide; /* the client size the game started with (0: not seen yet); its larger side */

/* ---- the render size ----
 * window_width=native: the square whose pixels match the headset runtime's own eye resolution (Virtual Desktop's
 * graphics quality) across this view, up to native_max - with DLSS on in the game it is the picture the upscaler fills,
 * from fewer pixels inside. A number fixes it instead. 0.15 had no ceiling: 3200 with Virtual Desktop at Godlike, and
 * the game ran 28-33 frames a second, unlocked (blurred in motion, as DLSS has fewer frames to rebuild from).
 * auto_size=1: when the frame lock has not held for 6 s of play (the game cannot keep up), one step of 256 px down at
 * once (a moment's hitch instead of judder), at most every 20 s, not below 1600. 0.13-0.14 stepped it by NVIDIA's GPU
 * load counter: with Virtual Desktop that counter is mostly its own encoding (the 0.14 session: 81-96% busy whatever
 * the size, while the lock held), and it shrank the picture for nothing. The load is still logged (gpu:). */
static int g_vrSize;            /* the VR window's width after an automatic step down (its shape kept); 0: none */
static int g_matchSize;         /* the size matching the runtime's eye resolution (0 unknown) */
/* ours spans tan(our half field of view) both ways, an eye's buffer its own field of view (from xrLocateViews); our
 * field of view as ApplyCameraOptics sets it */
static void NoteMatchSize(const InputState& in)
{
    uint32_t rec = XrRecommendedWidth();
    if (!rec || !in.eyesValid) return;
    float span = tanf(in.eyeFov[0].angleRight) - tanf(in.eyeFov[0].angleLeft), half = 0;
    for (int e = 0; e < 2; e++) half = fmaxf(half, fmaxf(in.eyeFov[e].angleUp, -in.eyeFov[e].angleDown));
    float fov = Clampf(2 * half + g_cfg.fovMarginDeg * kDeg, 40 * kDeg, 130 * kDeg);
    if (span < 0.5f) return;
    int w = (int)(2 * tanf(fov * 0.5f) * (float)rec / span) & ~15, was = g_matchSize;
    g_matchSize = (int)Clampf((float)w, 1280, (float)g_cfg.nativeMax);
    if (g_matchSize != was)
        LOG("render size: the headset runtime's eye pixels (%ux%u an eye) match %d across this view; %d (native_max %d)%s", rec, XrRecommendedHeight(), w,
            g_matchSize, g_cfg.nativeMax, g_cfg.windowWidth > 0 ? ", not used: window_width is a number" : ": the VR window's size");
}
/* the VR window: window_width x window_height (or native's square), an automatic step down keeping its shape (0 while
 * not known yet) */
static void VrWindow(int* w, int* h)
{
    if (GraphicsWindow(w, h)) return;
    int bw = g_cfg.windowWidth > 0 ? g_cfg.windowWidth : g_matchSize;
    int bh = g_cfg.windowWidth > 0 && g_cfg.windowHeight > 0 ? g_cfg.windowHeight : bw;
    if (g_vrSize > 0 && bw > 0) { bh = bh * g_vrSize / bw; bw = g_vrSize; }
    *w = bw;
    *h = bh;
}

static void KeepWindowSize(bool force = false)
{
    static double next;
    static int tries;
    double now = NowSeconds();
    if (force) { next = 0; tries = 0; }
    HWND window = XrGameWindow();
    RECT rc;
    if (!window || !GetClientRect(window, &rc)) return;
    if (!g_startW && rc.right > 0 && rc.bottom > 0)
    {
        g_startW = rc.right;
        g_startH = rc.bottom;
        g_startSide = g_startW > g_startH ? g_startW : g_startH;
        LOG("window: the game started at %dx%d; the VR window stays at least that big (smaller, DLSS draws grey static)", g_startW, g_startH);
    }
    int wantW, wantH;
    VrWindow(&wantW, &wantH);
    if (wantW <= 0 || wantH <= 0 || now < next || tries >= 4) return;
    next = now + 3;
    LONG style = GetWindowLongW(window, GWL_STYLE), ex = GetWindowLongW(window, GWL_EXSTYLE);
    RECT work = {0, 0, 0, 0};
    bool place = false;
    if (g_windowForCinema)
    {
        MONITORINFO mi = {sizeof mi};
        if (GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTOPRIMARY), &mi))
        {
            work = mi.rcWork;
            RECT frame = {0, 0, 0, 0};
            AdjustWindowRectEx(&frame, (DWORD)style, FALSE, (DWORD)ex);
            int maxW = (work.right - work.left) - (frame.right - frame.left), maxH = (work.bottom - work.top) - (frame.bottom - frame.top);
            wantW = maxW;
            wantH = maxW * 9 / 16;
            if (wantH > maxH) { wantH = maxH; wantW = maxH * 16 / 9; }
            place = true;
        }
    }
    else if (int lowW = g_startW, lowH = g_startH; (GraphicsInner(&lowW, &lowH), wantW < lowW || wantH < lowH))
    {
        int w = wantW, h = wantH;
        if (wantW == wantH) wantW = wantH = lowW > lowH ? lowW : lowH;
        else { wantW = wantW < lowW ? lowW : wantW; wantH = wantH < lowH ? lowH : wantH; }
        static bool told;
        if (!told) { told = true; LOG("window: %dx%d asked, %dx%d kept: no smaller than the game draws its world (DLSS: grey static)", w, h, wantW, wantH); }
    }
    if (rc.right == wantW && rc.bottom == wantH)
    {
        tries = 0;
        /* the window as wanted and the frames another size, 3 s apart twice: the game is not Windowed. Borderless and
         * fullscreen draw at the game's resolution setting whatever its window: the 0.20 test, after an Alt+Enter, played
         * at 1440 square in the 2560 window */
        static int odd;
        int fw, fh;
        XrFrameSize(&fw, &fh);
        odd = fw > 0 && (fw != wantW || fh != wantH) && !g_windowForCinema ? odd + 1 : 0;
        if (odd == 2)
            LOG("window: %dx%d, but the game draws %dx%d into it: its display mode is not Windowed (Alt+Enter switches it back, or its "
                "display options) - the VR picture stays %dx%d until it is", wantW, wantH, fw, fh, fw, fh);
        return;
    }
    if (!(style & WS_CAPTION))
    {
        if (tries++ == 0) LOG("window: the game is borderless or fullscreen (%ldx%ld); set Windowed in its display options to render at %dx%d",
            rc.right, rc.bottom, wantW, wantH);
        return;
    }
    RECT want = {0, 0, wantW, wantH};
    AdjustWindowRectEx(&want, (DWORD)style, FALSE, (DWORD)ex);
    UINT flags = SWP_NOZORDER | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS | (place ? 0 : SWP_NOMOVE);
    SetWindowPos(window, NULL, work.left, work.top, want.right - want.left, want.bottom - want.top, flags);
    LOG("window: %ldx%ld -> %dx%d (%s)", rc.right, rc.bottom, wantW, wantH, g_windowForCinema ? "menus: on the screen, 16:9" : "VR render size");
    tries++;
}

/* In play, the lock not holding and the game slower than the lock's rate for 6 s (it cannot keep up): one step down
 * now. The rate itself, not the lock alone: 0.16's lab ran its drop at 58-60 a second unlocked (the lock's retries had
 * failed in the menus and waited) and the old rule stepped 1952 -> 1696 -> 1600 for nothing. */
static void SizeDownNow(double now)
{
    static double lastAt = -100, slowSince = -1;
    float target = XrPaceTarget(), fps = XrGameRate();
    bool slow = g_cfg.frameLock && !XrPaceHolding() && target > 0 && fps > 1 && fps < target * 0.93f;
    if (!slow) { slowSince = -1; return; }
    if (slowSince < 0) slowSince = now;
    if (!g_cfg.autoSize || now - slowSince < 6 || now - lastAt < 20) return;
    if (g_cfg.graphics >= 0)
    {
        if (g_cfg.graphics > 0)
        {
            GraphicsSet(g_cfg.graphics - 1);
            Notice("graphics: a level down", "to keep the frame rate");
        }
        lastAt = now;
        slowSince = -1;
        return;
    }
    int was, wasH, floor = g_startSide > 1600 ? g_startSide : 1600;
    VrWindow(&was, &wasH);
    if (was <= floor) return;
    g_vrSize = was - 256 < floor ? floor : was - 256;
    lastAt = now;
    slowSince = -1;
    int w, h;
    VrWindow(&w, &h);
    LOG("render size: %.0f frames a second for 6 s, under the frame lock's %.0f: %dx%d -> %dx%d now", (double)fps, (double)target, was, wasH, w, h);
    KeepWindowSize(true);
}

void LabWindowSize(int w, int h) { g_cfg.graphics = -1; g_cfg.windowWidth = w; g_cfg.windowHeight = h; g_vrSize = 0; KeepWindowSize(true); LOG("lab: the VR window becomes %dx%d", w, h); }

/* The wrist pad's frame in local space: centre, right (along the forearm, towards the hand), up, normal (out of the
 * back of the forearm). On the Helldiver's drawn left forearm (first person, arms IK'd), over its own wrist screen; when
 * the drawn arm falls short of your hand (you reach further than its arm can: the 0.13 log, 2-9 cm on average while
 * calling stratagems) the frame moves the rest of the way, so it stays on your own forearm. 0.14 took the frame from the
 * left controller alone, and the headset showed the keys under the arm: the drawn arm's frame is the one that looked
 * right (0.13's map). Without the arm, the controller's: its grip's +X is the back of the left hand (OpenXR: away from
 * the palm), -Z runs through the fist, roughly along the forearm. */
static bool g_leftReachValid; /* the left arm was set this frame */
float g_padAt[4] = {0.170f, 0.060f, 105, -0.021f};
static float g_padMiss = -1; /* the last frame's: how far the drawn left hand fell short (m); -1 not on the drawn arm */
static bool WristPad(const InputState& in, bool firstPerson, V3* c, V3* right, V3* up, V3* n)
{
    g_padMiss = -1;
    const HandState& L = in.hand[0];
    if (!L.valid) return false;
    Q gq = ToQ(L.grip.orientation);
    V3 nn = QRot(gq, {Lefty() ? 1.0f : -1.0f, 0, 0}); /* (out of the back of that hand, where a watch is: OpenXR's +X comes out of the left one's palm and goes into the right one's) */
    V3 along = QRot(gq, {0, 0, -1});
    V3 centre = ToV(L.grip.position) + nn * 0.04f - Norm(along - nn * Dot(along, nn)) * 0.14f;
    /* (how far the wrist itself fell short: up to 0.41 by the hand's wield node, which the game puts elsewhere while he carries something - 27 cm
     * off with a shell - and the pad went as far: "when carrying ... the ui moves to an uncomfortable place") */
    V3 elbowW, wristW, miss = {0, 0, 0};
    bool onArm = firstPerson && g_cfg.armIk && g_leftReachValid && BodyForearm(ArmOf(0), &elbowW, &wristW) && BodyWristMiss(ArmOf(0), &miss);
    if (onArm && Len(miss) < 0.6f)
    {
        g_padMiss = Len(miss);
        V3 e = LocalPoint(elbowW + miss), w = LocalPoint(wristW + miss);
        along = Norm(w - e, along);
        centre = w - along * 0.12f + Norm(nn - along * Dot(nn, along), nn) * 0.05f; /* (a plate 17.5 cm long, behind the wrist) */
        /* On the armour's own screen (0.42): fixed to the forearm's bone, which turns with your hand now (body.cpp) */
        M3 rot;
        if (BodyForearmTurn(ArmOf(0), &rot)) /* (left-handed: the same place mirrored, on the inner side of the right forearm) */
        {
            V3 u = Norm(rot.r[2] - Norm(wristW - elbowW) * Dot(rot.r[2], Norm(wristW - elbowW))), s = Cross(Norm(wristW - elbowW), u);
            float a = (g_padAt[2] + (Lefty() ? 35 : 0)) * kDeg, m = Lefty() ? -1.0f : 1.0f; /* (the right one's bone lies that much further round) */
            nn = Norm(LocalDir(u * cosf(a) + s * (m * sinf(a))), nn);
            e = LocalPoint(elbowW); /* (on the arm as drawn, wherever your own hand is) */
            along = Norm(LocalPoint(wristW) - e, along);
            static double nextLab;
            if (LabActive() && NowSeconds() >= nextLab) { nextLab = NowSeconds() + 2; BodyLabDrift(); LOG("lab: pad: the drawn wrist %.1f cm short, the forearm %.1f cm, his size %.3f", (double)(Len(miss) * 100), (double)(Len(wristW - elbowW) * 100), (double)BodyShare()); }
            centre = e + along * g_padAt[0] + nn * g_padAt[1] + Norm(Cross(nn, along)) * (m * g_padAt[3]);
        }
    }
    else onArm = false;
    nn = Norm(nn - along * Dot(nn, along), nn);
    along = Norm(along - nn * Dot(along, nn), along);
    *c = centre;
    *right = Lefty() ? -along : along; /* (it reads from the elbow to the hand on the left arm, the other way on the right one) */
    *up = Norm(Cross(nn, *right));
    *n = nn;
    return true;
}

/* ---- two hands on the weapon ---- */

static bool g_twoHand;
static V3 g_twoAt;           /* ... where the left one counts as being, in the gun's frame (grip.h LeftHandAt) */
static bool g_leftItem;   /* the right hand's item drawn in the left hand (a grenade on X, a stratagem ball) */
/* A stim pressed in by the left hand: the game's Helldiver takes it with the right, holding nothing else for its 0.9 s (the
 * held entity is none). While that lasts, what each hand holds is drawn in the other. */
static double g_stimAt = -10;
static bool StimInLeft() { return NowSeconds() - g_stimAt < 2.5 && g_heldEntity == 0 && g_selection >= 1 && g_selection <= 3; }

/* ---- the eye and the arms (the body pass before the scene update, or the render step when that is not hooked) ---- */

static V3 g_relLocal;          /* torso mode: the head's offset from the root, in the root's own frame */
static V3 g_relWorld;          /* otherwise: the head bone's offset from the root, world axes, smoothed */
static InputState g_passIn;    /* the body pass's controller sample, for this frame's render step */
static bool g_passInValid;
static V3 g_passAnchor;        /* the eye anchor the body pass found (this frame's body) */
static bool g_passValid;
static uint32_t g_passRuns;
static double g_passMs, g_tickMs; /* the mod's own time on the game thread (stats) */
static V3 g_wristTarget[2];
static bool g_wristTargetValid[2];
static float g_survive[2];
static int g_surviveCount[2];

/* The eye. With the torso following the head (standing or crouched, the standing pose known): over the feet where the
 * standing head is, at the animated head's height taken slowly and only past 6 cm - walking bob, aiming sway and the
 * rifle stance never reach the camera, crouching does. Otherwise (prone, diving, the pose not known yet): the head
 * bone's place relative to the body, smoothed in the body's frame. Then eye_forward / eye_up - except low (the head
 * under 80 cm over the feet: prone, a dive, down in a ragdoll), where the eye eases to the head's middle, 8 cm up and
 * nothing ahead: the face's front is what meets the ground and walls, and an eye there, its near plane 4 cm out, saw
 * through them (the 0.18 test: "if I dive or hit a wall, my camera goes inside the terrain"). */
static V3 g_behindAhead = {0, 0, -1}; /* a vehicle seen from behind: which way is ahead (local space, level) */
static bool g_torsoMode, g_lowState;
static float g_eyeLow; /* 0 standing .. 1 low, eased */
/* As tall as you (0.42). How much taller than the game's Helldiver you are: HEIGHT's own number, or - automatic - your headset's height over
 * your room's floor, the one you stand at: the highest it stays at for some seconds in all (stooping, sitting down and jumping do not
 * count). Under 1.35 m you sit: then as the game has him. He grows to it, legs, back and arms (body.cpp BodySize). */
static float g_lift;        /* metres, eased */
static float g_tall;        /* you, standing: the eyes over the floor (0 not known yet) */
static float g_floorY;      /* your floor, in the room's space */
static void HowTall(const InputState& in)
{
    static float held[110]; /* seconds at each height, a centimetre each from 1.10 m */
    static double last, nextLook;
    static int logs;
    double now = NowSeconds();
    float dt = Clampf((float)(now - last), 0, 0.1f);
    last = now;
    if (in.floorKnown) g_floorY = in.floorY;
    float tall = ToV(in.head.position).y - in.floorY;
    if (in.floorKnown && tall > 1.10f && tall < 2.19f) held[(int)((tall - 1.10f) * 100)] += dt;
    if (now >= nextLook)
    {
        nextLook = now + 1;
        float best = 0;
        for (int i = 109; i >= 0 && !best; i--)
        {
            float s = 0;
            for (int k = i; k > i - 4 && k >= 0; k--) s += held[k];
            if (s > 5) best = 1.10f + (float)(i - 1) * 0.01f;
        }
        if (best > 0 && fabsf(best - g_tall) > 0.015f && logs++ < 20) LOG("height: your eyes are %.2f m over your floor as you stand%s", (double)best, best < 1.35f ? " (sitting: the Helldiver's own height)" : "");
        if (best > 0) g_tall = best;
    }
    float want = g_cfg.eyeLift;
    if (g_cfg.heightAuto) want = g_tall > 1.35f && BodyHeadTall() > 1 ? Clampf(g_tall - BodyHeadTall() - g_cfg.eyeUp, -0.30f, 0.25f) : 0;
    g_lift += (want - g_lift) * (1 - expf(-dt * 2.5f));
    if (fabsf(want - g_lift) < 0.002f) g_lift = want;
}
static float Share() { float t = BodyHeadTall(); return t > 1 && BodyRestKnown() ? (t + g_lift) / t : 1; }
static V3 EyeOffset(V3 flatFwdWorld)
{
    float up = g_cfg.eyeUp + (BodyShare() == 1 ? g_lift : 0); /* (his head is up there itself, once he has grown) */
    return flatFwdWorld * (g_cfg.eyeForward * (1 - g_eyeLow)) + V3{0, 0, up + (0.08f - up) * g_eyeLow};
}
static double g_statHeadZ, g_statEyeZ; /* stats: the head bone's height over the feet, the eye's (torso mode) */
static int g_statEyeN;
/* Heights here are world heights over the root: knocked over, the root's own frame turns over with the body, and 0.19
 * - smoothing the head's place in that frame - swung the eye through the ground as it turned (its log: the head "0.91 m
 * under the feet" at every knock-down; your test: the empty world when diving or thrown). Now the head's place is
 * smoothed in world axes - the eye only goes where the head has just been - and low, never below the head's middle. */
static V3 EyeAnchor(V3 root, const M3& rootRot, V3 headBone, V3 flatFwdWorld)
{
    V3 rel = headBone - root;
    V3 relLocal = {Dot(rel, rootRot.r[0]), Dot(rel, rootRot.r[1]), Dot(rel, rootRot.r[2])};
    if (g_torsoMode) { g_statHeadZ += relLocal.z; g_statEyeZ += g_relLocal.z; g_statEyeN++; }
    if (!g_relInit) { g_relLocal = relLocal; g_relWorld = rel; g_relInit = true; }
    if (g_lowState ? rel.z > 0.95f : rel.z < 0.8f)
    {
        g_lowState = !g_lowState;
        static int logs;
        if (logs++ < 40) LOG("eye: %s (the head %.2f m over the feet)", g_lowState ? "low - in the head's middle" : "up again", (double)rel.z);
    }
    g_eyeLow += ((g_lowState ? 1.0f : 0.0f) - g_eyeLow) * 0.12f;
    bool known = g_cfg.torsoFollow && g_cfg.armIk && BodyRestKnown(), wasTorso = g_torsoMode;
    /* the torso's way needs the root upright: tipped over, or seated in something that leans (0.34's Pelican: "my camera fell
     * to under the boots during takeoff"), the head's place in the root's own frame points anywhere - the head itself is used */
    bool level = rootRot.r[2].z > 0.85f;
    if (!known || g_warTable || !level) g_torsoMode = false; /* (at the war table the game leans the Helldiver over it: the eye goes along) */
    else if (g_torsoMode && rel.z < 0.8f) g_torsoMode = false;
    else if (!g_torsoMode && rel.z > 0.95f) g_torsoMode = true;
    V3 offset;
    if (g_torsoMode)
    {
        if (!wasTorso) g_relLocal = relLocal;
        V3 rest = BodyHeadRest();
        float z = g_relLocal.z, dz = relLocal.z - z, band = 0.06f;
        if (fabsf(dz) > band) z += (dz - (dz > 0 ? band : -band)) * 0.3f;
        /* HEIGHT automatic: your own eyes' height, whatever his stance makes of his. In a mission he stands with his knees bent, his gun up, his head
         * at 1.50 m of its 1.69 - every player was that much too small, and set HEIGHT 20 cm up for it. You crouching for real is your head's own
         * way down (Lean); him crouching by the stick takes you down by as much as him (his head at 1.17). */
        if (g_cfg.heightAuto && g_tall > 1.35f && !g_ride.what)
        {
            static float share = 1;
            float a = relLocal.z / BodyShare(), up = Clampf((a - 1.24f) / 0.14f, 0, 1), want = g_physCrouch ? 1 : a / 1.5f + (1 - a / 1.5f) * up * up * (3 - 2 * up);
            share += (want - share) * 0.12f;
            z = (g_tall - g_cfg.eyeUp) * share;
            g_relLocal = {rest.x, rest.y, Clampf(z, 0.6f, 2.2f)};
        }
        else
        g_relLocal = {rest.x, rest.y, Clampf(z, 0.6f, rest.z + 0.1f)};
        offset = VxM(g_relLocal, rootRot);
        g_relWorld = offset; /* a fall eases from here */
    }
    else offset = g_relWorld = Lerp(g_relWorld, rel, Clampf(g_cfg.headSmoothing, 0.01f, 1));
    V3 eye = root + offset + EyeOffset(flatFwdWorld);
    if (g_lowState) eye.z = fmaxf(eye.z, headBone.z + 0.04f);
    /* at a terminal (interaction mode) the eye eases after this over a third of a second, blended in and out as quickly:
     * the Helldiver's typing rocks its head and body, and the 0.20 test felt it ("it shakes the camera a bit") */
    static V3 slow;
    static float atTerminal;
    atTerminal = Clampf(atTerminal + (TerminalActive() ? 0.06f : -0.06f), 0, 1);
    slow = atTerminal > 0 ? Lerp(slow, eye, 0.06f) : eye;
    eye = Lerp(eye, slow, atTerminal);
    static float riding;
    static V3 seat, from;
    if (RideEyeBehind(WorldDir(g_behindAhead), &from)) { riding = 0; return from; }
    /* at a gun, in a mech: over the head, without its shaking (the gun's kick, the mech's steps) */
    bool car = RideEye(headBone, &from), up = !car && (g_ride.what == RIDE_GUN || g_ride.what == RIDE_MECH);
    riding = Clampf(riding + (up || car ? 0.06f : -0.06f), 0, 1);
    if (riding <= 0) return eye;
    if (car) from = from + flatFwdWorld * g_cfg.eyeForward;
    if (up)
    {
        V3 over = headBone + V3{0, 0, g_ride.what == RIDE_GUN ? g_cfg.mountedUp : g_cfg.mechUp}, side = over - root;
        if (riding <= 0.07f) { seat = side; from = over; }
        seat = Lerp(seat, side, 0.1f);
        from = {root.x + seat.x, root.y + seat.y, from.z + (over.z - from.z) * 0.15f};
    }
    return Lerp(eye, from, riding);
}

/* The chest's yaw (world): where the head looks, kept within 25 degrees of it and drifting to it, like a body under
 * a head that looks around. A snap turn sets it at once. */
static double g_useAt = -10;  /* Y last held: the game's camera goes with your view (what you look at is what is used) */
static bool g_useAim;
double g_labTakenUntil; /* lab: his hands taken till then (a valve's stand-in) */
static bool g_handOut;        /* the free hand stretched out and closed (it uses what it reaches for) */
static float g_chestYaw;
static bool g_chestInit;
static float ChestYaw(float headYaw)
{
    if (!g_chestInit) { g_chestYaw = headYaw; g_chestInit = true; }
    float d = WrapRad(headYaw - g_chestYaw);
    const float dead = 25 * kDeg;
    if (d > dead) g_chestYaw += d - dead;
    else if (d < -dead) g_chestYaw += d + dead;
    g_chestYaw = WrapRad(g_chestYaw + WrapRad(headYaw - g_chestYaw) * 0.04f);
    return g_chestYaw;
}

/* The standing pose the torso takes: on the ship, standing still with empty hands for 1.5 s. */
static void MaybeCaptureRest(V3 root)
{
    if (BodyRestKnown() || !g_cfg.torsoFollow) return;
    static V3 ref;
    static double since = -1;
    if (GameState() != HF_STATE_SHIP || g_selection != 0 || g_cinema) { since = -1; return; }
    if (since < 0 || Len(root - ref) > 0.02f) { ref = root; since = NowSeconds(); return; }
    if (NowSeconds() - since > 1.5 && !BodyCaptureRest()) since = NowSeconds() + 5; /* not standing: again later */
}

/* Your lean: the head's offset from where it was at the last recenter (local space), moving the eye. In first person it
 * stays near the body, which the game keeps out of walls and the ground while nothing keeps the eye out: 15 cm ahead,
 * 25 cm aside or back (0.18 let it 40 cm, into walls), easing in over the last 40%; low (prone, a dive) 8 cm and never
 * down. Your head past that: g_leanOver, and the view's edges darken, as a wall would stop your head. */
static float g_leanOver;
static float SoftLimit(float v, float limit)
{
    float knee = limit * 0.6f, room = limit - knee;
    return v <= knee ? v : knee + room * (v - knee) / (v - knee + room);
}
static V3 Lean(V3 hp, V3 fwdLocal, bool firstPerson)
{
    g_leanOver = 0;
    if (!g_cfg.usePosition) return {0, 0, 0};
    V3 d = (hp - g_headCenter) * (g_cfg.positionScale / g_cfg.worldScale);
    /* with physical crouch the game crouches the body (and the eye with it): only small head bobs on top */
    float down = g_cfg.physicalCrouch ? -0.15f : -0.9f, up = g_cfg.physicalCrouch ? 0.15f : 0.3f;
    if (g_cfg.heightAuto && g_tall > 1.35f && g_torsoMode) { d.y = hp.y - g_floorY - g_tall; down = -0.95f; up = 0.3f; } /* (your head's own height over your floor, one to one) */
    if (!firstPerson)
    {
        float horiz = sqrtf(d.x * d.x + d.z * d.z);
        if (horiz > 1.5f) { d.x *= 1.5f / horiz; d.z *= 1.5f / horiz; }
        d.y = Clampf(d.y, down, up);
        return WorldDir(d);
    }
    V3 fw = Norm({fwdLocal.x, 0, fwdLocal.z}, {0, 0, -1}), side = {-fw.z, 0, fw.x};
    float a = d.x * fw.x + d.z * fw.z, s = d.x * side.x + d.z * side.z, low = g_eyeLow;
    float aMax = (a > 0 ? 0.15f : 0.25f) * (1 - low) + 0.08f * low, sMax = 0.25f * (1 - low) + 0.08f * low;
    float r = sqrtf((a / aMax) * (a / aMax) + (s / sMax) * (s / sMax)); /* 1: at the limit */
    if (r > 1e-4f)
    {
        float k = SoftLimit(r, 1.0f) / r;
        g_leanOver = sqrtf(a * a + s * s) * (1 - k);
        a *= k;
        s *= k;
    }
    float y = Clampf(d.y, down * (1 - low), up);
    return WorldDir(fw * a + side * s + V3{0, y, 0});
}

/* The left hand on each weapon where the game holds it - its foregrip, its handguard, a pistol's other hand. Every gun's
 * model has a joint for the left wrist (its name unknown, its hash 0x67C94E4B; weapons.cpp): its place and axes in the gun's
 * frame (rows: right, forward, up; metres from the gun's root, which is the right hand's grip), kept per weapon. (The
 * animation is no guide: in the lab its left wrist hung 55 cm away, at the Helldiver's side.) The user: "in regular game
 * they have each a specific hand position, isn't it possible to snap the left hand to it?" */
static bool g_emptyHand; /* (the right hand empty: below) */
struct SupportGrip { uint64_t res; V3 pos; M3 rot; bool told; };
static SupportGrip g_support[16];
static int g_supportNext;
static const SupportGrip* g_supportNow; /* the held weapon's, once known */
static void LearnSupport()
{
    g_supportNow = NULL;
    if (g_selection < 1 || g_selection > 3 || !g_heldResource || g_emptyHand) return;
    SupportGrip* s = NULL;
    for (auto& k : g_support) if (k.res == g_heldResource) s = &k;
    if (!s)
    {
        GunPoints gun;
        WeaponsGunPoints(&gun); /* (a melee weapon has no muzzle, but may have the left hand's place) */
        if (!gun.haveLeft) return;
        s = &g_support[g_supportNext++ % 16];
        *s = {g_heldResource, gun.left, MNormRows(gun.leftRot), false};
    }
    g_supportNow = s;
    if (!s->told)
    {
        s->told = true;
        LOG("hands: the left hand's place on %016llx, the gun's own: %.0f cm ahead of the right, %.0f up, %.0f aside",
            (unsigned long long)s->res, (double)(s->pos.y * 100), (double)(s->pos.z * 100), (double)(s->pos.x * 100));
    }
}
/* that place from the right controller (local space), the gun held along its axes; false: not learnt yet */
static bool SupportPoint(V3 rGrip, V3 right, V3 fwd, V3 up, V3* at)
{
    if (!g_supportNow) return false;
    const V3& p = g_supportNow->pos;
    *at = rGrip + right * (Lefty() ? -p.x : p.x) + fwd * p.y + up * p.z;
    return true;
}

/* the held weapon's frame from the right controller alone, local space: a gun along its ray, a melee weapon along its handle (grip.h) */
static Q HeldFrame(const HandState& R);
/* The controllers as the two hands: 1 the one with the gun, 0 the other (Lefty). The sticks stay where they are - walking on the left, turning on
 * the right - unless they are to trade too; the menu button is on the left controller alone. */
static bool Sample(InputState* in)
{
    if (!XrSample(in)) return false;
    if (!Lefty()) return true;
    HandState l = in->hand[0], r = in->hand[1];
    in->hand[0] = r;
    in->hand[1] = l;
    if (g_cfg.gunHand == 1)
    {
        in->hand[0].stick = l.stick; in->hand[0].stickClick = l.stickClick;
        in->hand[1].stick = r.stick; in->hand[1].stickClick = r.stickClick;
    }
    in->hand[0].menu = l.menu || r.menu;
    in->hand[1].menu = false;
    return true;
}
static InputState Physical(const InputState& in) /* (back as they are, for the game's menus: an Xbox pad's buttons have their places) */
{
    InputState o = in;
    if (!Lefty()) return o;
    o.hand[0] = in.hand[1]; o.hand[1] = in.hand[0];
    if (g_cfg.gunHand == 1) { o.hand[0].stick = in.hand[0].stick; o.hand[0].stickClick = in.hand[0].stickClick; o.hand[1].stick = in.hand[1].stick; o.hand[1].stickClick = in.hand[1].stickClick; }
    o.hand[0].menu = in.hand[0].menu; o.hand[1].menu = false;
    return o;
}
static Q HeldFrame(const HandState& R)
{
    if (!R.valid) return QIdentity();
    const HeldWeapon& held = WeaponsHeld();
    return WeaponFrame(ToQ(R.grip.orientation), ToQ(R.aim.orientation), held.melee, held.tilt + (held.melee ? g_cfg.meleeTilt : g_cfg.weaponPitchDeg));
}

/* The weapon's axes in local space: that frame, with two hands turned so the left hand's place on it (g_twoAt) lies on the line
 * between them. */
/* A gun's weight (0.42). A controller weighs nothing, and a machine gun swung about like a pointer. The drawn gun - and its shots, which go
 * where it points - comes after the hand as a thing with some weight does: at once when you move slowly, behind when you swing it, settling
 * without swinging past. How much: the game's own ergonomics of each gun (a pistol about nothing, a heavy support weapon most), less with
 * both hands on it. Its grip stays in your hand: only where it points has weight. A critically damped spring, about the hand. */
static float g_weighMost, g_weighHeft; /* the most the gun was behind the hand since the last note, radians */
static void Weigh(const InputState& in, V3* fwd, V3* up)
{
    static Q at;
    static V3 spin;
    static int64_t base;
    static uint64_t of;
    const HeldWeapon& held = WeaponsHeld();
    if (!g_cfg.weaponWeight || held.melee || g_selection < 1 || g_selection > 3 || g_emptyHand || g_ride.what) { of = 0; return; }
    V3 f = Norm(*fwd), u = Norm(*up - f * Dot(*up, f), {0, 1, 0}), r = Cross(f, u);
    Q want = QFromAxes(r, u, -f);
    if (of != g_heldResource) { of = g_heldResource; at = want; spin = {0, 0, 0}; base = in.predBase; return; }
    if (in.predBase != base)
    {
        float dt = (float)((double)(in.predBase - base) * 1e-9), e = held.ergonomics;
        base = in.predBase;
        float heft = e > 0 ? Clampf((85 - e) / 70, 0, 1) : g_selection == 3 ? 0.8f : g_selection == 1 ? 0.35f : 0.05f;
        if (g_selection == 2) heft *= 0.4f;
        float k = (g_cfg.weaponWeight > 1 ? 70 - 60 * heft : 110 - 88 * heft) * (g_twoHand ? 1.6f : 1.0f); /* (0.43: slower, most of all the heavy ones - "slow movement helps with aim too") */
        Q d = QMul(want, QConj(at));
        if (d.w < 0) d = {-d.x, -d.y, -d.z, -d.w};
        float a = 2 * acosf(Clampf(d.w, -1, 1));
        if (!(dt > 0) || dt > 0.15f || a > 70 * kDeg) { at = want; spin = {0, 0, 0}; }
        else
        {
            int n = (int)ceilf(dt * k / 0.35f);
            n = n < 1 ? 1 : n > 40 ? 40 : n;
            float h = dt / (float)n;
            for (int i = 0; i < n; i++)
            {
                d = QMul(want, QConj(at));
                if (d.w < 0) d = {-d.x, -d.y, -d.z, -d.w};
                V3 v = {d.x, d.y, d.z};
                float l = Len(v), angle = 2 * atan2f(l, d.w);
                spin = spin + (v * (l > 1e-7f ? angle / l : 0) * (k * k) - spin * (2 * k)) * h;
                float s = Len(spin);
                if (s > 1e-6f) at = QNorm(QMul(QAxisAngle(spin, s * h), at));
            }
            g_weighHeft = heft;
            g_weighMost = fmaxf(g_weighMost, acosf(Clampf(Dot(QRot(at, {0, 0, -1}), f), -1, 1)));
        }
    }
    *fwd = QRot(at, {0, 0, -1});
    *up = QRot(at, {0, 1, 0});
}

struct WeaponAxes { V3 fwd, up, right, rGrip, lGrip; };
static WeaponAxes Weapon(const InputState& in)
{
    const HandState& R = in.hand[1];
    const HandState& L = in.hand[0];
    WeaponAxes w;
    w.rGrip = ToV(R.grip.position);
    w.lGrip = ToV(L.grip.position);
    Q frame = HeldFrame(R);
    V3 fwd = QRot(frame, {0, 0, -1}), up = QRot(frame, {0, 1, 0});
    if (g_twoHand)
    {
        Q q = TwoHandTurn(Norm(Cross(fwd, up)), fwd, up, g_twoAt, w.lGrip - w.rGrip);
        fwd = QRot(q, fwd);
        up = QRot(q, up);
    }
    Weigh(in, &fwd, &up);
    w.fwd = fwd;
    w.up = Norm(up - fwd * Dot(up, fwd), {0, 1, 0});
    w.right = Norm(Cross(fwd, w.up));
    return w;
}

static bool g_wantPoint;  /* the right hand points (the stratagem keypad) */
/* The right grip twice: the hand empty. The game has no such state in a mission - its Helldiver goes on holding the gun - so the gun
 * is carried along far under the ground, and everything that goes with one rests: the trigger, the aim (the game's camera is your
 * view's again, so what you look at is what you use), the counter. The grip twice, the trigger, the stick's click or a weapon
 * taken from a shoulder brings it back. (g_emptyHand: above) */
static void EmptyHand(bool on, const char* why)
{
    if (on == g_emptyHand) return;
    g_emptyHand = on;
    g_twoHand = false;
    XrHaptic(1, 0.4f, 0.04f);
    static int logs;
    if (logs++ < 60) LOG("hands: the right one %s (%s)", on ? "empty: the gun out of sight" : "has the gun again", why);
}
/* ---- (0.44) RELOAD by hand ----
 * The free hand closed at the hip (on the gun hand's other side) takes a magazine: the game's own reload starts, as with B, and the
 * gun's magazine - its attach_mag joint, on 67 of the game's 128 guns - is drawn in that hand, out of the gun. Pushed back to its place
 * under the gun it is in: a click in both hands, and the gun fires again (the trigger is held back until then; the game's reload runs
 * all the while, so it is no slower than B). Let go of it anywhere else: it is dropped, none is in the gun, and the next one is at the
 * hip. A gun without a magazine of that name shows nothing in the hand and takes it at the place under its grip. B still reloads. */
enum { MAG_NONE, MAG_IN_HAND, MAG_DROPPED };
static struct
{
    int state = MAG_NONE;
    double since = 0;
    uint32_t entity = 0, selection = 0, unit = 0;
    int node = -1, parent = -1;
    bool known = false;              /* a magazine joint to draw */
    V3 rel{};                        /* its place in the gun's frame: where it goes in */
    M3 relRot{};                     /* its rotation in the gun's frame */
    float rest[15] = {};             /* its own local pose, put back after */
    int restore = 0;                 /* frames left to put it back in */
} g_mag;
static bool MagHoldsFire() { return g_mag.state != MAG_NONE; }
static void MagEnd(const char* why)
{
    if (g_mag.state == MAG_NONE) return;
    LOG("reload by hand: %s (%.1f s)", why, NowSeconds() - g_mag.since);
    g_mag.state = MAG_NONE;
    g_mag.restore = g_mag.known ? 3 : 0;
}
/* the free hand closed at the hip (Tick) */
static void MagTake(double now, bool melee)
{
    if (g_mag.state == MAG_IN_HAND || melee || g_selection < 1 || g_selection > 3 || !g_heldEntity || g_emptyHand || g_ride.what) return;
    if (g_mag.state == MAG_DROPPED)
    {
        g_mag.state = MAG_IN_HAND;
        g_mag.since = now;
        XrHaptic(0, 0.5f, 0.05f);
        LOG("reload by hand: another magazine taken from the hip");
        return;
    }
    Ammo a;
    if (WeaponsHeldAmmo(&a) && (a.spare <= 0 || (a.kind != AMMO_HEAT && a.capacity > 0 && a.rounds >= a.capacity)))
    {
        XrHaptic(0, 0.15f, 0.02f);
        LOG("reload by hand: nothing taken - %s", a.spare <= 0 ? "no magazines left" : "the gun is full");
        return;
    }
    GunPoints gp;
    if (!WeaponsGunPoints(&gp) || !gp.haveRoot) return;
    g_mag = {};
    g_mag.state = MAG_IN_HAND;
    g_mag.since = now;
    g_mag.entity = g_heldEntity;
    g_mag.selection = g_selection;
    g_mag.rel = gp.haveMag ? gp.mag : V3{0, 0.06f, -0.12f}; /* (none named: the place under the grip, the slap's) */
    g_mag.relRot = {{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
    if (WeaponsMagNode(&g_mag.unit, &g_mag.node, &g_mag.parent))
    {
        const float* lp = g_eng.localPose(g_mag.unit, g_mag.node);
        const float* wp = g_eng.worldPose(g_mag.unit, g_mag.node);
        float w[16];
        g_mag.known = lp && wp && !g_hf->read((uintptr_t)lp, g_mag.rest, sizeof g_mag.rest) && !g_hf->read((uintptr_t)wp, w, sizeof w);
        if (g_mag.known)
            g_mag.relRot = MNormRows(MMul(MNormRows({{{w[0], w[1], w[2]}, {w[4], w[5], w[6]}, {w[8], w[9], w[10]}}}), MT(gp.rot)));
    }
    InputTap(g_cfg.keyReload, 80);
    XrHaptic(0, 0.5f, 0.05f);
    LOG("reload by hand: a magazine taken from the hip%s; the game reloads, the trigger waits for it to go in (%.0f cm under the gun's root)",
        g_mag.known ? ", drawn in the hand" : " (none drawn: the gun names no magazine)", (double)(Len(g_mag.rel) * 100));
}
/* the body pass, the free hand drawn (world): the magazine in it, or gone in */
static const V3 kMagInHand = {0, 0.04f, 0.05f}; /* the magazine's top from the wrist, in the hand's frame (right, ahead, up) */
static void MagPass(V3 hand, const M3& handRot)
{
    if (g_mag.restore > 0)
    {
        BodyGunNodeSet(g_mag.unit, g_mag.node, g_mag.rest);
        if (--g_mag.restore == 0) BodyGunNodeSet(0, -1, NULL);
        return;
    }
    if (g_mag.state == MAG_NONE) return;
    GunPoints gp;
    if (!WeaponsGunPoints(&gp) || !gp.haveRoot || gp.unit != g_mag.unit) return;
    V3 well = gp.root + gp.rot.r[0] * g_mag.rel.x + gp.rot.r[1] * g_mag.rel.y + gp.rot.r[2] * g_mag.rel.z;
    V3 top = hand + handRot.r[0] * kMagInHand.x + handRot.r[1] * kMagInHand.y + handRot.r[2] * kMagInHand.z;
    static double labAt;
    if (LabActive() && g_mag.state == MAG_IN_HAND && NowSeconds() - labAt > 0.5)
    {
        labAt = NowSeconds();
        V3 go = LocalDir(well - top);
        LOG("lab: reload by hand: the magazine %.1f cm from its place; to go %.3f %.3f %.3f (the hand's room)", (double)(Len(well - top) * 100), (double)go.x, (double)go.y, (double)go.z);
    }
    if (g_mag.state == MAG_IN_HAND && Len(top - well) < 0.09f)
    {
        XrHaptic(0, 0.8f, 0.06f);
        XrHaptic(1, 0.6f, 0.06f);
        MagEnd("the magazine pushed in");
        return;
    }
    if (!g_mag.known) return;
    float v[15];
    if (g_mag.state == MAG_IN_HAND)
    {
        if (BodyGunNodePose(g_mag.unit, g_mag.node, g_mag.parent, top, MNormRows(MMul(g_mag.relRot, handRot)), 1, v)) BodyGunNodeSet(g_mag.unit, g_mag.node, v);
    }
    else
    {
        memcpy(v, g_mag.rest, sizeof v); /* dropped: none in the gun (drawn at its place, too small to see) */
        v[12] = v[13] = v[14] = 0.001f;
        BodyGunNodeSet(g_mag.unit, g_mag.node, v);
    }
}

/* world: added to the right hand's target while it points, so its drawn fingertip lands on the pointer's tip. The hand
 * is placed as on the gun's grip and then turned to point, which left the fingertip anywhere up to a hand's length off
 * the pointer (the 0.15 test: "the right hand spawns way off"); the miss, measured on the drawn hand each frame, moves
 * the target until they meet. */
static V3 g_pointFix;
double g_labNoAimUntil;   /* lab: the aim key let go until then (the game opens its map only then) */
bool g_labSenseAnywhere;  /* lab: the terminal watch outside missions too (the ship) */
/* Arm IK onto the controllers, and the head hidden. rootRot: the body's frame (the chest's when the torso follows). */
static void SolveArms(const InputState& in, const M3& rootRot)
{
    g_leftReachValid = false;
    if (!g_avatar.skeleton || !g_cfg.armIk) return;
    const HandState& R = in.hand[1];
    const HandState& L = in.hand[0];
    WeaponAxes w = Weapon(in);
    V3 bodyRight = Norm(rootRot.r[0], {0, -1, 0}), bodyFwd = Norm(rootRot.r[1], {1, 0, 0});
    /* the game's recoil, seen: the gun drawn as high as its shots climb, about the hand, and back a little (only drawn:
     * the shots already climb that much) */
    float climb = R.valid && !g_emptyHand ? WeaponsClimb() : 0;
    if (climb > 0.001f)
    {
        float c = cosf(climb), s = sinf(climb);
        V3 f = w.fwd * c + w.up * s, u = w.up * c - w.fwd * s, l = w.lGrip - w.rGrip;
        l = w.right * Dot(l, w.right) + f * Dot(l, w.fwd) + u * Dot(l, w.up);
        w.fwd = f;
        w.up = u;
        w.rGrip = w.rGrip - f * (climb * 0.3f);
        w.lGrip = w.rGrip + l;
    }
    if (R.valid && !RideOnWheel(1)) /* (a hand on a car's wheel: as the game has it) */
    {
        M3 rot = {{WorldDir(w.right), WorldDir(w.fwd), WorldDir(w.up)}};
        g_wristTarget[1] = WorldPoint(w.rGrip) + (g_wantPoint ? g_pointFix : V3{0, 0, 0});
        g_wristTargetValid[1] = true;
        BodySolveArm(ArmOf(1), g_wristTarget[1], rot, bodyRight, bodyFwd);
    }
    if (L.valid && !RideOnWheel(0))
    {
        Q lq = ToQ(L.aim.orientation);
        V3 lTarget = w.lGrip;
        M3 rot = {{WorldDir(QRot(lq, {1, 0, 0})), WorldDir(QRot(lq, {0, 0, -1})), WorldDir(QRot(lq, {0, 1, 0}))}};
        V3 lWorld = WorldPoint(lTarget);
        bool onGun = g_twoHand && g_supportNow; /* (the wrist itself goes to the gun's left-hand joint) */
        if (onGun)
        {
            /* the gun's own left-hand joint, in the gun's frame as drawn */
            M3 gun = {{WorldDir(w.right), WorldDir(w.fwd), WorldDir(w.up)}};
            V3 p = g_supportNow->pos;
            M3 lies = g_supportNow->rot;
            if (Lefty()) { p.x = -p.x; lies = BodyMirrorWrist(lies); } /* (his right wrist, on the gun's other side) */
            lWorld = WorldPoint(w.rGrip) + gun.r[0] * p.x + gun.r[1] * p.y + gun.r[2] * p.z;
            rot = MNormRows(MMul(lies, gun));
        }
        else if (g_twoHand)
        {
            lTarget = w.rGrip + w.fwd * Dot(w.lGrip - w.rGrip, w.fwd); /* the left hand on the weapon's line */
            lWorld = WorldPoint(lTarget);
            /* the palm turned up under the gun: held as the gun's frame, the hand closed round it as round a vertical
             * grip (a tester: "as if there were a foregrip") */
            float r = (Lefty() ? -g_cfg.supportRollDeg : g_cfg.supportRollDeg) * kDeg;
            V3 hr = w.right * cosf(r) + w.up * sinf(r), hu = w.up * cosf(r) - w.right * sinf(r);
            rot = {{WorldDir(hr), WorldDir(w.fwd), WorldDir(hu)}};
        }
        g_wristTarget[0] = lWorld;
        g_wristTargetValid[0] = true;
        g_leftReachValid = true;
        BodySolveArm(ArmOf(0), g_wristTarget[0], rot, bodyRight, bodyFwd, onGun);
        MagPass(lWorld, rot);
        static double nextHandLog;
        static bool wasTwo;
        V3 wr;
        if (g_twoHand != wasTwo || (g_twoHand && NowSeconds() >= nextHandLog && LabActive()))
        {
            nextHandLog = NowSeconds() + 2;
            static int logs;
            if (logs++ < 60 && BodyNodeWorld(g_avatar.arm[ArmOf(0)][2], &wr, NULL))
                LOG("hands: %s (%s); the left wrist %.1f cm from its target", g_twoHand ? "both on the gun" : "the left one off the gun",
                    onGun ? "its own left-hand place" : "the barrel's line", (double)(Len(wr - g_wristTarget[0]) * 100));
        }
        wasTwo = g_twoHand;
        bool stim = StimInLeft();
        bool toLeft = (g_leftItem || stim) && !g_twoHand;
        if (Lefty()) toLeft = false; /* (what he holds in his right hand - a grenade, a ball - is there already, the other hand's) */
        if (toLeft || !g_emptyHand) BodyItemToLeft(toLeft, g_wristTarget[0], rot);
        M3 right = {{WorldDir(w.right), WorldDir(w.fwd), WorldDir(w.up)}};
        BodyItemToRight(stim && R.valid && !g_twoHand && !Lefty(), g_wristTarget[1], right);
    }
    /* left-handed: the game's Helldiver holds his gun in the right hand; it is drawn, and shoots, in the left */
    if (Lefty() && R.valid && !g_leftItem && !g_emptyHand && !g_ride.what && g_selection >= 1 && g_selection <= 3 && g_heldEntity)
        BodyItemToLeft(true, g_wristTarget[1], {{WorldDir(w.right) * (g_cfg.gunMirror ? -1.0f : 1.0f), WorldDir(w.fwd), WorldDir(w.up)}}); /* (mirrored: its magazine, bolt and sights as for the other hand) */
    if (g_emptyHand && R.valid && !g_leftItem && g_selection >= 1 && g_selection <= 3 && !StimInLeft())
        BodyItemToLeft(true, g_wristTarget[1] + V3{0, 0, -30}, {{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}});
    if (R.valid && g_wantPoint && !Lefty()) BodyPointRight(WorldDir(QRot(ToQ(R.aim.orientation), {0, 0, -1})));
    BodyCaptureOverrides(); /* the engine's world step puts these back after the animation re-applies */
}

/* Before the main world's scene update (main.cpp's hook): the animation has written this frame's local poses. World
 * poses are refreshed from them, the eye is placed on this frame's body, the torso and the arms are solved and the head
 * hidden - then the scene update carries all of it to the renderer (through the world-from-local hook). */
static bool g_dropVr; /* the drop in VR (drop_3d): no body, the game's camera's place */
static void TurnWithCar(V3 headFwdLocal)
{
    bool boarded;
    float d = RideTurned(&boarded);
    if (boarded) { V3 b = B(headFwdLocal); d = WrapRad(d - atan2f(b.y, b.x)) - g_yaw; } /* you face its front */
    g_yaw = WrapRad(g_yaw + d);
    /* from behind a vehicle: behind it as you faced it getting in. Turned well away from it for a second: behind it that way, in
     * one step */
    static uint32_t of;
    static double awaySince;
    V3 ahead = Norm({headFwdLocal.x, 0, headFwdLocal.z}, {0, 0, -1});
    if (!RideBehind()) { of = 0; return; }
    double now = NowSeconds();
    if (Dot(ahead, g_behindAhead) > 0.34f) awaySince = now;
    if (of != g_ride.unit || now - awaySince > 1) { g_behindAhead = ahead; of = g_ride.unit; awaySince = now; }
}
double g_bodyPassAt = -10;
void BodyPass()
{
    /* (WritesHeld too: the frame a world swaps in may reach here before Tick sees it and turns to the flat screen) */
    if (!g_cfg.cameraOverride || !g_cfg.firstPerson || (g_cinema && !g_menuAround) || g_sceneMode || g_dropVr || !XrActive() || !g_avatar.unit || WritesHeld()) return;
    double t0 = NowSeconds();
    InputState in;
    if (!Sample(&in) || !BodyUpdate()) return;
    HowTall(in);
    BodySize(g_ride.what ? 1 : Share());
    /* the render step this frame uses the same sample: the camera and the arms from one moment (and one prediction) */
    g_passIn = in;
    g_passInValid = true;
    g_bodyPassAt = NowSeconds();
    V3 root, headBone;
    M3 rootRot;
    if (!BodyNodeWorld(0, &root, &rootRot) || g_avatar.head < 0 || !BodyNodeWorld(g_avatar.head, &headBone, NULL)) return;
    if (g_cinema && Len(headBone - g_menuEye) > 0.8f) return; /* (a menu took the Helldiver elsewhere: seen from outside, as the game has it) */
    V3 hp = ToV(in.head.position);
    TurnWithCar(QRot(ToQ(in.head.orientation), {0, 0, -1}));
    V3 viewFwd = WorldDir(QRot(ToQ(in.head.orientation), {0, 0, -1}));
    V3 flat = Norm({viewFwd.x, viewFwd.y, 0}, {1, 0, 0});
    MaybeCaptureRest(root);
    if (LabActive()) LabHands();
    g_passAnchor = EyeAnchor(root, rootRot, headBone, flat);
    bool behind = RideBehind();
    g_eye = g_passAnchor + Lean(hp, QRot(ToQ(in.head.orientation), {0, 0, -1}), !behind);
    g_head = hp;
    /* the upper body under the head (its head bone where the eye's offsets put it), then the arms from its shoulders */
    M3 chest = rootRot;
    bool seat = behind || g_ride.what == RIDE_GUN || g_ride.what == RIDE_MECH; /* (as the game has it) */
    bool emoting = NowSeconds() < g_emoteUntil;
    bool torso = !emoting && !g_ride.what && g_torsoMode && BodyTorso(ChestYaw(atan2f(flat.y, flat.x)), g_eye - EyeOffset(flat), &chest);
    if (!torso) g_chestInit = false;
    if (!seat && !emoting) LearnSupport();
    if (seat) g_leftReachValid = false;
    else if (!emoting) SolveArms(in, torso ? chest : rootRot);
    if (g_cfg.hideHead && !behind) BodyHideHead();
    /* where the wrists ended up: CheckArmsSurvived compares this with the scene after its update */
    for (int h = 0; h < 2; h++)
    {
        V3 e;
        g_wristTargetValid[h] = g_wristTargetValid[h] && BodyForearm(ArmOf(h), &e, &g_wristTarget[h]);
    }
    g_passValid = true;
    if (LabActive()) BodyLabKeep();
    g_passRuns++;
    g_passMs += (NowSeconds() - t0) * 1000.0;
}

/* After the scene update (at the render step): how far the wrists are from where the body pass put them. Near zero:
 * the bones the renderer gets are ours. Far: something after the pass moved them - the game's physics in a ragdoll. */
static void CheckArmsSurvived()
{
    for (int h = 0; h < 2; h++)
    {
        V3 e, w;
        if (!g_wristTargetValid[h] || !BodyForearm(ArmOf(h), &e, &w)) continue;
        g_survive[h] += Len(w - g_wristTarget[h]);
        g_surviveCount[h]++;
        g_wristTargetValid[h] = false;
    }
}

/* The game's open menu presenter (MenuStates +0x4294; 0 when none); *known false when the menu states are not found. */
static uint32_t MenuPresenter(bool* known)
{
    *known = false;
    HfMenuStates* m = hf_global_MenuStates(g_mod);
    uint32_t presenter = 0, depth = 0;
    if (!m || g_hf->read((uintptr_t)m + 0x4294, &presenter, 4) || g_hf->read((uintptr_t)m + 0x42B0, &depth, 4)) return 0;
    if (presenter > 4096 || depth > 16) return 0; /* not the layout this build documents */
    *known = true;
    return presenter;
}

/* The stim in the left hand (Y held): a small syringe drawn as a quad at the hand. */
static void ShowStim(bool on, const HandState& L, V3 eye)
{
    static uint32_t px[64 * 160];
    static bool drawn;
    if (!drawn)
    {
        Canvas c = {px, 64, 160};
        Clear(c, RGBA(0, 0, 0, 0));
        Fill(c, 26, 4, 38, 22, RGBA(230, 230, 220, 255));        /* the plunger */
        Fill(c, 14, 22, 50, 28, RGBA(200, 200, 190, 255));
        FillV(c, 18, 28, 46, 118, RGBA(120, 255, 140, 240), RGBA(40, 170, 70, 240)); /* the barrel, green */
        Frame(c, 18, 28, 46, 118, 3, RGBA(240, 255, 240, 255));
        Fill(c, 24, 118, 40, 130, RGBA(200, 200, 190, 255));
        Fill(c, 30, 130, 34, 156, RGBA(235, 235, 235, 255));     /* the needle */
        XrSetOverlayImage(OVL_STIM, px);
        drawn = true;
    }
    if (!on || !L.valid) { XrSetOverlay(OVL_STIM, false, {}, 0); return; }
    XrSetOverlay(OVL_STIM, true, FacingEye(ToV(L.grip.position) + V3{0, 0.05f, 0}, eye), 0.035f);
}

/* The left hand against the body (local space): within 17 cm of the torso's line from the neck to the hips, in front. */
static bool AgainstBody(V3 hand, V3 head, V3 flatFwd)
{
    V3 top = head + V3{0, -0.15f, 0} + flatFwd * 0.04f;
    float y = Clampf(hand.y, head.y - 0.95f, top.y);
    V3 axis = {top.x, y, top.z};
    V3 d = hand - axis;
    d.y = 0;
    return hand.y < top.y + 0.05f && hand.y > head.y - 1.0f && Len(d) < 0.17f && Dot(d, flatFwd) > -0.08f;
}

uint32_t g_hudParts;
/* Part of the Helldiver itself (world): within 15 cm of its head, its arms (shoulder - elbow - wrist), its middle (the feet
 * up to the head) or the held gun (its root to its muzzle). The depth probe sees all of these close to the eye too - the 0.34.1
 * lab: "a surface" 4 cm off with the head low, its own helmet and shoulders. */
static float SegmentDistance(V3 p, V3 a, V3 b)
{
    V3 ab = b - a;
    float t = Clampf(Dot(p - a, ab) / fmaxf(Dot(ab, ab), 1e-6f), 0, 1);
    return Len(p - (a + ab * t));
}
static bool OwnBody(V3 p)
{
    V3 root, head;
    if (!BodyNodeWorld(0, &root, NULL)) return false;
    bool haveHead = g_avatar.head >= 0 && BodyNodeWorld(g_avatar.head, &head, NULL);
    if (haveHead && (Len(p - head) < 0.15f || SegmentDistance(p, root, head) < 0.22f)) return true;
    for (int h = 0; h < 2; h++)
    {
        V3 j[3];
        bool ok = true;
        for (int k = 0; k < 3 && ok; k++) ok = g_avatar.arm[h][k] >= 0 && BodyNodeWorld(g_avatar.arm[h][k], &j[k], NULL);
        if (ok && (SegmentDistance(p, j[0], j[1]) < 0.15f || SegmentDistance(p, j[1], j[2]) < 0.15f)) return true;
    }
    GunPoints gun;
    if (WeaponsGunPoints(&gun) && gun.haveRoot)
    {
        V3 tip = gun.haveMuzzle ? gun.muzzle : gun.root + gun.fwd * 0.8f;
        if (SegmentDistance(p, gun.root, tip) < 0.15f) return true;
    }
    return false;
}

/* The eye in a model (0.34.1, 0.35.1). The game's depth (stereo.cpp's probe, three frames late) says how much of the middle
 * of the view lies within 9 cm of the eye, within 5 cm, and the nearest. Half of it and a quarter, its nearest point not of the Helldiver
 * itself (OwnBody): the face is against something - where it touched, how near it was and which way the head went are kept.
 * The near plane (4 cm) then cuts that surface away as the head goes on, and the probe sees past it: the head having gone on
 * past the surface, it is in the model - dark, until it is back out (behind where it touched), 80 cm away, or 5 s on. Without
 * DLSS there is no probe: never. */
volatile LONG g_probeLogs; /* lab ("probe"): the next readings to the log */
static bool UpdateThrough(double now, V3 eye, V3 fwd)
{
    static bool through, pressed;
    static V3 at, way;
    static float depth;
    static double touchedAt = -10, freshAt = -10;
    static int logs;
    float cover, veryNear, nearest;
    if (StereoProbeRead(&cover, &veryNear, &nearest))
    {
        freshAt = now;
        if (g_probeLogs > 0 && InterlockedDecrement(&g_probeLogs) >= 0)
            LOG("lab: probe: %.0f%% within 9 cm, %.0f%% within 5 cm, the nearest %.2f m", (double)(cover * 100), (double)(veryNear * 100), (double)nearest);
        bool was = pressed;
        /* (half the middle within 9 cm and a quarter within 5: a solid face against it, not grass blades or a twig) */
        bool close = cover > 0.5f && veryNear > 0.25f;
        bool own = close && OwnBody(eye + fwd * nearest);
        pressed = close && !own;
        if (pressed) { at = eye; way = fwd; depth = nearest; touchedAt = now; }
        if (pressed != was && logs++ < 60) LOG("eye: %s (%.0f%% of the view's middle within 9 cm, the nearest %.1f cm)", pressed ? "against a surface" : "off the surface", (double)(cover * 100), (double)(fminf(nearest, 9.99f) * 100));
        if (!through && !pressed && !own && now - touchedAt < 0.8 && Dot(eye - at, way) > fmaxf(depth - 0.04f, 0.0f) + 0.01f)
        {
            through = true;
            if (logs++ < 60) LOG("eye: in a model (%.1f cm past where it touched, %.1f cm off then): dark", (double)(Dot(eye - at, way) * 100), (double)(depth * 100));
        }
    }
    if (through && (Dot(eye - at, way) < 0 || Len(eye - at) > 0.8f || now - touchedAt > 5 || now - freshAt > 1))
    {
        through = false;
        touchedAt = -10; /* (a new touch first: 0.36 went in and out again each frame, the eye still past) */
        if (logs++ < 60) LOG("eye: out of the model again");
    }
    return through;
}

void Tick()
{
    double tickStart = NowSeconds();
    g_tickNo++;
    g_hudParts = 0;
    EyesIdle(); /* one picture this frame, unless play says both eyes below */
    NetBodySend(NowSeconds() - g_bodyPassAt < 0.15 && GameState() == HF_STATE_MISSION); /* (teammates: how this body lies, as the pass made it) */
    BodyClearOverrides(); /* this frame's world matrices are made; the next body pass captures afresh */
    GameKeys();
    LabPoll();
    InputUpdate();
    XrPresentWatch(NowSeconds());
    static double lastTick;
    double now0 = NowSeconds(), dt = lastTick > 0 ? now0 - lastTick : 1.0 / 60;
    lastTick = now0;
    /* the title screen's "press any key": pressed by itself, on to the ship (skip_title) - only with the game's window
     * settled in front (InputSettled: no Alt; the 0.20 test's Enter met the focus fix's Alt, and the game went borderless) */
    {
        static double titleSince = -1, nextPress;
        if (g_cfg.skipTitle && XrActive() && GameState() == HF_STATE_TITLE)
        {
            if (titleSince < 0) titleSince = now0;
            if (now0 - titleSince > 1.5 && now0 >= nextPress && InputSettled() && !GraphicsSettling(now0))
            {
                InputTap(VK_RETURN, 80);
                nextPress = now0 + 4;
                LOG("title: Enter pressed for you (skip_title=1)");
            }
        }
        else titleSince = -1;
    }
    MonitorNotice(now0);
    if (!g_cfg.cameraOverride || !XrActive())
    {
        CursorConfine(0);
        HudLayer(HUD_LEAVE);
        g_menuAround = false;
        InputReleaseAll();
        PanelTick(PanelInput());
        XrSetLaser(false);
        XrSetPanelPose(false, {}, 0);
        return;
    }
    InputState in;
    if (g_passInValid) in = g_passIn;
    else if (!Sample(&in)) return;
    g_passInValid = false;
    NoteMatchSize(in);
    if (!g_reachKnown) { Span s[2]; EyeReach(in, s); }
    static double sandboxNote;
    if (now0 >= sandboxNote && InputSandboxed()) { Notice("no controls: sandbox on", "HellForge settings: sandbox off"); sandboxNote = now0 + 10; }
    NoticeFrame(in, now0);
    KeepWindowSize();
    PadTryInstall(g_mod);
    {
        /* a controller in use while another window has the front: bring the game back */
        bool used = false;
        for (const HandState& h : in.hand)
            used |= h.valid && (h.button1 || h.button2 || h.stickClick || h.menu || h.trigger > 0.5f || h.squeeze > 0.6f ||
                fabsf(h.stick.x) > 0.5f || fabsf(h.stick.y) > 0.5f);
        FocusKeep(used);
    }

    uintptr_t world = (uintptr_t)g_eng.mainWorld();
    if (!world) return;
    if (world != g_seenWorld)
    {
        static int logs;
        if (g_seenWorld && logs++ < 40) LOG("world: the game's main world is another now: 2 s without writes into the game");
        if (g_seenWorld) ForgetCameraObject("the game's main world is another");
        g_seenWorld = world;
        g_menuEyeOk = false;
        g_cameraHoldUntil = now0 + 2.0;
    }
    if (g_cameraRef == 0)
    {
        g_cameraRef = FindCamera(world);
        if (!g_cameraRef) { if (++g_cameraMisses == 120) LOG("no camera unit near the render pose yet"); return; }
        LOG("camera unit %08x", g_cameraRef);
    }
    void* cameraUnit = g_eng.unitFromHandle(g_cameraRef);
    uintptr_t poses = UnitPoses((uintptr_t)cameraUnit);
    float game[16];
    if (!cameraUnit || !poses || g_hf->read(poses, game, sizeof game)) { g_cameraRef = 0; return; }
    V3 gameForward = Norm({game[3], game[4], game[5]}, {1, 0, 0});
    V3 gamePos = {game[9], game[10], game[11]};
    float gameYaw = atan2f(gameForward.y, gameForward.x), gamePitch = asinf(Clampf(gameForward.z, -1, 1));

    Q hq = ToQ(in.head.orientation);
    V3 hp = ToV(in.head.position);
    V3 headFwdLocal = QRot(hq, {0, 0, -1});
    if (g_recenter)
    {
        V3 b = B(headFwdLocal);
        g_yaw = gameYaw - atan2f(b.y, b.x);
        g_headCenter = hp;
        g_recenter = false;
        g_relInit = false;
        LOG("recentered: play space yaw %.1f deg", (double)(g_yaw / kDeg));
    }

    HandState& L = in.hand[0];
    HandState& R = in.hand[1];
    SticksAsMenu(in, now0);

    /* cinema (menus as a flat screen): the game's own menu state (MenuStates: the open presenter, 0 when none - the war
     * table 15, the loadout 14, the game menu 1, the armory...), the title and the mission preparation, the hellpod
     * until the Helldiver lands, and F4 by hand */
    uint32_t state = GameState();
    static uint32_t cameraState = 0xFFFFFFFFu;
    if (state != cameraState)
    {
        if (cameraState != 0xFFFFFFFFu) { ForgetCameraObject("the game's state changed: its worlds swap"); g_cameraHoldUntil = now0 + 2.0; }
        cameraState = state;
    }
    V3 avatarRoot = {0, 0, 0};
    bool haveAvatar = BodyRefresh(world, gamePos) && BodyNodeWorld(0, &avatarRoot, NULL);
    static double stickPushedAt = -10;
    if (L.stick.x * L.stick.x + L.stick.y * L.stick.y > 0.36f) stickPushedAt = now0;
    bool walkIntent = now0 - stickPushedAt < 1.5;
    /* how fast the Helldiver itself moves (m/s, frame to frame) */
    float rootSpeed = 0;
    {
        static V3 lastRoot;
        static double lastAt = -1;
        if (haveAvatar && lastAt > 0 && now0 > lastAt) rootSpeed = Len(avatarRoot - lastRoot) / (float)(now0 - lastAt);
        lastRoot = avatarRoot;
        lastAt = haveAvatar ? now0 : -1;
    }
    /* The hellpod: from a mission's start, and from the game's spawn event after a death (it comes as the new Helldiver is
     * made, high up in its pod - not as it lands), until the pod has fallen and stands: faster than 15 m/s for 0.2 s, then
     * slower than 2 m/s for 0.6 s. Walking ends it too (someone who joins on the ground), and a spawn with no fall in 4 s.
     * 0.24 took the spawn event for the landing: every reinforcement's fall then looked like the extraction's Pelican
     * (below), and the screen stayed flat until the player had stood still for 4 s - 8 to 15 s, longer if they ran. */
    static bool inPod;
    {
        static bool wasOnGround, fell;
        static double podSince, fastSince = -1, stillSince = -1, walkRefAt;
        static V3 walkRef;
        static uint32_t podState;
        bool onGround = LocalOnGround();
        bool enters = state == HF_STATE_MISSION && (podState != state || (onGround && !wasOnGround));
        wasOnGround = onGround;
        podState = state;
        if (state != HF_STATE_MISSION) inPod = false;
        else if (enters) { inPod = true; fell = false; podSince = now0; fastSince = stillSince = -1; walkRefAt = -10; }
        if (inPod && haveAvatar && !LocalIsDown())
        {
            if (rootSpeed < 15) fastSince = -1;
            else if (fastSince < 0) fastSince = now0;
            else if (!fell && now0 - fastSince > 0.2) { fell = true; LOG("drop: the hellpod falls (%.0f m/s)", (double)rootSpeed); }
            if (rootSpeed > 2) stillSince = -1;
            else if (stillSince < 0) stillSince = now0;
            if (now0 - walkRefAt > 1.0) { walkRef = avatarRoot; walkRefAt = now0; }
            V3 d = avatarRoot - walkRef;
            const char* why = fell && stillSince > 0 && now0 - stillSince > 0.6 ? "the hellpod stands"
                : walkIntent && d.x * d.x + d.y * d.y > 1.2f * 1.2f && fabsf(d.z) < 0.5f ? "walking on the ground"
                : onGround && !fell && now0 - podSince > 4 ? "no fall: on the ground already" : NULL;
            if (why) { inPod = false; LOG("drop: landed (%s), %.1f s after it began", why, now0 - podSince); }
        }
    }
    bool down = LocalIsDown();
    bool hellpod = state == HF_STATE_MISSION && (inPod || down);
    /* Carried off: out of the hellpod, the Helldiver faster than 30 m/s for 0.4 s - the extraction's Pelican flying away.
     * From there until the mission ends the Helldiver's bones and the game camera are left alone: 0.20's test crashed the
     * game 40 ms into the extraction's cutscene, the mod still setting both as the cutscene took them over (the same crash in
     * the game's renderer as the ship's intro gave 0.11-0.17 when the mod did that). Seen around you from the game's camera
     * (0.35, below). Slower than 8 m/s (a run) for 4 s in the same world, it was something else: VR again - not in the world
     * the extraction's film swaps in (0.34.1 took the Helldiver standing in it for "on foot again"). */
    static bool carried;
    static uintptr_t carriedIn; /* the world it was carried off in */
    {
        static double fastSince = -1, slowSince = -1;
        float speed = rootSpeed;
        if (state != HF_STATE_MISSION || hellpod) { carried = false; fastSince = slowSince = -1; }
        else if (!carried)
        {
            if (speed < 30) fastSince = -1;
            else if (fastSince < 0) fastSince = now0;
            else if (now0 - fastSince > 0.4)
            {
                carried = true;
                carriedIn = world;
                slowSince = -1;
                LOG("player: carried off at %.0f m/s (the Pelican leaving): seen from the game's camera until the mission ends", (double)speed);
            }
        }
        else if (haveAvatar && world == carriedIn)
        {
            if (speed > 8) slowSince = -1;
            else if (slowSince < 0) slowSince = now0;
            else if (now0 - slowSince > 4) { carried = false; fastSince = -1; LOG("player: on foot again after being carried: VR again"); }
        }
    }
    /* the drop in VR (drop_3d), looked around from where the game's own camera is: the hellpod's fall and its landing.
     * The title and the launch before a mission stay on the flat screen: both are the game's films - the title the 0.17
     * lab saw unmoved by a 40 degree head turn, the launch the 0.17 test saw stuck to the view, its camera never set (the
     * field of view read back the mod's own 104 degrees). The time down after a death too, since 0.34 (down_3d): seen
     * from the game's own camera, over your fallen Helldiver, in VR - not a floating screen (the user: "same when dying,
     * it could be shown in 3rd person instead of floating window"). */
    bool drop3d = g_cfg.drop3d && hellpod && (!down || g_cfg.down3d);
    bool stateMenu = !drop3d && (state == HF_STATE_TITLE || state == HF_STATE_PREPARE_MISSION || hellpod);
    /* the flat screen whatever cinema_auto says: nothing may be written into the game then (WritesHeld, carried off) */
    bool held = now0 < g_cameraHoldUntil;
    int menuInput = MenuInputMode();
    bool presenterKnown = false;
    uint32_t presenter = MenuPresenter(&presenterKnown);
    static uint32_t lastPresenter = 0xFFFFFFFF;
    if (presenterKnown && presenter != lastPresenter)
    {
        LOG("menu: presenter %u%s", presenter, presenter ? " open" : " (none: play)");
        if (!presenter) BindsLoad(); /* (the controls may have been changed in it) */
        if (lastPresenter == 1) GraphicsCheck(); /* its options may have been changed */
        lastPresenter = presenter;
    }
    {
        /* (before anything of the game's gets the controllers) */
        float w, h;
        CinemaSize(&w, &h);
        OptionsFrame(&in, g_cinema && presenter == 1, g_cinemaScreen, w, h, now0);
    }
    GraphicsFrame(now0, !held && !inPod && !presenter && (state == HF_STATE_TITLE || state == HF_STATE_SHIP || state == HF_STATE_MISSION));
    PicturesFrame(state, presenter, !held && !hellpod, now0);
    if (L.menu && !g_prev.hand[0].menu)
    {
        /* never with Ctrl or Shift down (Ctrl+Esc opens Start, Ctrl+Shift+Esc the Task Manager) */
        InputHold(g_cfg.keyStratagem, false);
        InputHold(g_cfg.keySprint, false);
        if (menuInput != 1) InputTap(g_cfg.keyMenu, 80); /* the virtual pad's START does it otherwise */
    }
    /* Scenes (0.34.1): the game draws its main world through a camera of its own - the destroyer's jump between planets,
     * the launch, the glide back to the ship, the Pelican flying off. The game's real world is shown around you from that
     * camera's place, turned with your head (eyes.cpp draws the second camera with it), not as a flat picture (the user:
     * "the game already has HD assets that look phenomenal ... why can't that be present during the travel screen or the
     * hellpod falling screen"). */
    /* (the VR camera's own object known before any scene is judged - only read, twice a second while unknown: the 0.35.1 lab
     * started with it unknown, took the VR camera itself for a camera of the game's own after the ship's arrival, and stayed in
     * that "scene" for good - no play, Y did nothing) */
    if (!g_cameraObj && !held) FindCameraQuietly(cameraUnit, now0);
    float scenePose[16];
    bool sceneMainViewport = false;
    void* sceneWorld = NULL;
    uintptr_t sceneCam = g_cfg.scenes360 ? EyesSceneCamera(scenePose, &sceneMainViewport, &sceneWorld) : 0;
    /* (0.42) where that camera stands now, its world updated for this frame - not where the last picture was drawn from, a frame ago. The
     * ship and its camera fly at a hundred metres a second and more: the eye a frame behind, the ship stood as much further ahead as that
     * frame had taken, another way each frame - the loading scenes shook with every uneven frame ("janky sometimes") */
    if (sceneCam)
    {
        float now[16];
        if (CameraWorldPose(sceneCam, now) && Len({now[4], now[5], now[6]}) > 0.5f && Len(V3{now[12] - scenePose[12], now[13] - scenePose[13], now[14] - scenePose[14]}) < 500) memcpy(scenePose, now, sizeof now);
        EyesSceneUsed(scenePose);
    }
    /* (0.35: under a menu of its own too - the mission's summary over the extraction's film, its screen in front of you - but
     * not the loadout's or the war table's, which have their own views, nor the game menu's: its options make the game's
     * textures anew without a word. Not on the title: there the game shows flat pictures - the Ministry of Truth's notice, its
     * logo - over an empty dark world, the 0.35 lab saw.) */
    bool menuUp = presenterKnown && presenter != 0;
    bool sceneWanted = sceneCam && !g_manualCinema && !(menuUp && (presenter == 1 || presenter == 14 || presenter == 15)) && !drop3d && GraphicsTwoEyes() &&
        (state == HF_STATE_SHIP || state == HF_STATE_MISSION || state == HF_STATE_PREPARE_SHIP || state == HF_STATE_PREPARE_MISSION);
    /* Films through the game's own camera (0.35). The bridge after READY UP, the walk into the pod, the Pelican lifting off: the
     * game moves the camera the mod steers in play through them, so eyes.cpp sees no camera of its own there - and 0.34.1 showed
     * them in first person, from the Helldiver's head in the pod, or as a flat screen. Now the world is around you from where
     * that camera is, turned with your head, as the scenes above (the user, of 0.34.1: "after ready to go ... just leave the view
     * of the starship like in the default game, but 360 view, not floating window"; "when the pelican lifts off, show the 360
     * whole surroundings"):
     *   board     Y at a hellpod: no menu opens at once (the war table's and the armory's open within 50 ms), and the game walks
     *             the Helldiver in on its own - 30 cm along the floor, the stick still (not a turn: the body follows your head's
     *             turns too) - until the loadout opens (6 s at most);
     *             first person broke the body there (the user: "is okay if the camera follows the animation for that")
     *   ready     the loadout closed on the ship, until the launch's world comes (walking ends it - the stick pushed and the
     *             Helldiver 0.8 m along the floor from the pod: the loadout left with B)
     *   carried   the Pelican's flight, until its world goes (in the extraction's film after it: that film's own camera, a
     *             scene, or the console as before)
     *   summary   the mission's summary (23) in the mission's world - over your fallen Helldiver when it failed: the world
     *             around you from the game's camera, the summary's screen before you (0.35 had it a flat screen in the dark)
     * (0.35-0.36 also took the ship's arrival as the game starts for one - the game's camera far from the Helldiver - and the
     * user had rather arrive as the Helldiver: "it was better before, just arriving as the helldiver directly".) */
    enum { FILM_NONE, FILM_CARRIED, FILM_READY, FILM_SUMMARY, FILM_BOARD };
    int film = FILM_NONE;
    {
        static double readyAt = -10, pushedSince = -1, boardArmAt = -10, boardAt = -10;
        static V3 readyFrom, boardFrom;
        static uint32_t before;
        static bool yBefore;
        static int logs;
        if (presenterKnown)
        {
            if (before == 14 && presenter == 0 && state == HF_STATE_SHIP)
            {
                readyAt = now0;
                readyFrom = avatarRoot;
                if (logs++ < 40) LOG("film: the loadout closed on the ship: the pod and its drop from the game's camera, around you");
            }
            before = presenter;
        }
        bool pushed = L.stick.x * L.stick.x + L.stick.y * L.stick.y > 0.36f;
        pushedSince = !pushed ? -1 : pushedSince < 0 ? now0 : pushedSince;
        V3 walked = avatarRoot - readyFrom;
        bool walks = pushedSince >= 0 && now0 - pushedSince > 0.3 && haveAvatar && walked.x * walked.x + walked.y * walked.y > 0.8f * 0.8f;
        if (readyAt > 0 && (state != HF_STATE_SHIP || menuUp || walks || now0 - readyAt > 25))
        {
            if (logs++ < 40) LOG("film: the pod's view over (%s)", state != HF_STATE_SHIP ? "the launch" : menuUp ? "a menu" : walks ? "you walk" : "25 s");
            readyAt = -10;
        }
        /* boarding a hellpod */
        V3 rootNow;
        bool rootOk = haveAvatar && BodyNodeWorld(0, &rootNow, NULL);
        bool yNow = L.button2;
        if (state == HF_STATE_SHIP && !menuUp && !g_cinema && rootOk && yNow && !yBefore && boardAt < 0)
        {
            boardArmAt = now0;
            boardFrom = rootNow;
        }
        yBefore = yNow;
        if (boardArmAt > 0 && boardAt < 0)
        {
            V3 moved = rootNow - boardFrom;
            if (state != HF_STATE_SHIP || menuUp || pushed || !rootOk || now0 - boardArmAt > 2.0) boardArmAt = -10;
            else if (moved.x * moved.x + moved.y * moved.y > 0.3f * 0.3f)
            {
                boardAt = now0;
                if (logs++ < 40) LOG("film: the game walks the Helldiver on its own after Y (%.2f m): from the game's camera, around you", (double)Len({moved.x, moved.y, 0}));
            }
        }
        if (boardAt > 0 && (state != HF_STATE_SHIP || menuUp || (pushedSince >= 0 && now0 - pushedSince > 0.5) || now0 - boardAt > 6))
        {
            if (logs++ < 40) LOG("film: the walk-in's view over (%s)", menuUp ? "a menu: the loadout" : state != HF_STATE_SHIP ? "the state changed" : pushedSince >= 0 ? "you walk" : "6 s");
            boardAt = boardArmAt = -10;
        }
        bool summary = menuUp && presenter == 23 && state == HF_STATE_MISSION && !sceneCam;
        if (g_cfg.scenes360 && !g_manualCinema && GraphicsTwoEyes())
            film = summary ? FILM_SUMMARY : drop3d ? FILM_NONE : carried && state == HF_STATE_MISSION && world == carriedIn ? FILM_CARRIED : readyAt > 0 ? FILM_READY :
                boardAt > 0 ? FILM_BOARD : FILM_NONE;
    }
    {
        static double unwantedSince = -1;
        /* (the stratagem list the controllers hold open is not a menu to leave VR for) */
        bool menuOpen = presenterKnown && presenter != 0 && !StratOpen();
        bool want = g_manualCinema || held || carried || sceneWanted || film || (g_cfg.cinemaAuto && (stateMenu || menuOpen));
        g_menuMode = presenterKnown && presenter != 0;
        if (want)
        {
            unwantedSince = -1;
            if (!g_cinema)
            {
                char why[96];
                if (g_manualCinema) snprintf(why, sizeof why, "F4");
                else if (held) snprintf(why, sizeof why, "the game's worlds swap: 2 s without writes into it");
                else if (carried) snprintf(why, sizeof why, "carried off: the extraction");
                else if (menuOpen) snprintf(why, sizeof why, "a menu: presenter %u", presenter);
                else if (sceneWanted) snprintf(why, sizeof why, "a scene of the game's own camera, shown around you");
                else if (film) snprintf(why, sizeof why, "a film through the game's camera, shown around you from its place");
                else snprintf(why, sizeof why, "%s", state == HF_STATE_TITLE ? "the title screen" : hellpod ? "until the Helldiver lands: the hellpod, or down and the reinforcement"
                    : "the mission preparation");
                EnterCinema(in, why);
            }
        }
        else if (g_cinema)
        {
            /* a moment's grace: one menu hands over to the next */
            if (unwantedSince < 0) unwantedSince = now0;
            if (now0 - unwantedSince > 0.35)
            {
                g_cinema = false;
                g_warTable = false;
                g_cinemaW = 0;
                unwantedSince = -1;
                static int logs;
                if (g_menuInWorld && logs++ < 60)
                    LOG("menu: its screen stood in the world around you for %u of %u frames, your body in it for %u", g_menuInWorld, g_menuFrames, g_menuBody);
                g_menuFrames = g_menuInWorld = g_menuBody = 0;
                LOG("cinema: off (%s)", drop3d ? "the drop, in VR" : state == HF_STATE_MISSION && !hellpod ? "the Helldiver is on the ground, no menu open" : "no menu open");
            }
        }
    }

    /* the window: the VR one, menus too; the 16:9 on-screen one only while menu_input=2 has the sticks work the menus
     * as a mouse (set by hand: auto's own guess is the mouse for the moment before the game first reads the pad - the
     * 0.16 lab's title screen - and that window draws grey with DLSS) */
    bool menuWindow = g_cinema && g_cfg.menuInput == 2;
    if (menuWindow != g_windowForCinema)
    {
        g_windowForCinema = menuWindow;
        KeepWindowSize(true);
    }

    /* a terminal, the extraction's code pad or a valve (terminal.cpp): Y twice. Y's edge from this frame's raw
     * controllers against the last frame's raw ones (g_prev holds what play saw, which interaction mode clears). */
    {
        static bool yBefore;
        TerminalSense ts;
        ts.now = now0;
        ts.mission = (state == HF_STATE_MISSION || g_labSenseAnywhere) && !hellpod && !down && !g_cinema && !g_menuMode && !StratOpen() && haveAvatar;
        ts.interact = L.button2 && !yBefore;
        ts.stickPushed = sqrtf(L.stick.x * L.stick.x + L.stick.y * L.stick.y) > 0.5f;
        ts.root = avatarRoot;
        static bool outBefore;
        ts.used = ts.interact || (g_handOut && !outBefore);
        outBefore = g_handOut;
        ts.handsTaken = (g_selection >= 1 && g_selection <= 4 && !g_heldEntity && !g_ride.what) || (LabActive() && NowSeconds() < g_labTakenUntil);
        TerminalUpdate(ts);
        yBefore = L.button2;
    }
    TerminalFrame(in, now0);
    g_canEmote = state == HF_STATE_MISSION && !hellpod && !down && haveAvatar && !g_ride.what && !StratOpen() && !TerminalActive();
    if (!g_cinema) g_tableHand.on = g_tableHand.hold = false;
    if (menuInput == 1) FeedPad(in, g_cinema);
    else if (TerminalActive())
    {
        static int logs;
        if (logs++ == 0) LOG("interact: the game reads no gamepad (menu_input), so interaction mode reaches nothing");
    }
    /* nothing of play while a terminal, a pad or a valve has the controllers (the pad has them); their poses stay: the
     * hands are drawn */
    static bool letGo = true; /* what left the terminal is let go before it plays again: A would dive, Y take it once more */
    if (TerminalActive()) letGo = false;
    else if (!L.button2 && !R.button1 && !R.button2 && fabsf(L.stick.x) + fabsf(L.stick.y) + fabsf(R.stick.x) + fabsf(R.stick.y) < 0.4f) letGo = true;
    if (!letGo)
        for (HandState& h : in.hand)
        {
            h.trigger = h.squeeze = 0;
            h.stick = {0, 0};
            h.stickClick = h.button1 = h.button2 = h.menu = false;
        }
    CursorConfine(g_cinema ? 1 : 2);

    static bool cinemaKeysReleased;
    if (!g_cinema) cinemaKeysReleased = false;
    if (g_cinema)
    {
        /* The game draws its own view; the frame is shown flat. In menus the controllers are an Xbox pad (the game reads
         * XInput): sticks, A B X Y, grips = bumpers, triggers, stick clicks, the menu button = START. Without a pad the
         * sticks work a mouse: the left stick the cursor, A / right trigger click, B back, the right stick pans (with the
         * right grip: zoom), the right grip right-clicks. */
        float fov = RestoreCameraOptics();
        PushInfo push = Push(in, false);
        static uint32_t which; /* (its last moment, closing, is still the same menu's) */
        if (presenter) which = presenter;
        bool inWorld = (g_cfg.menuVr > 1 || (g_cfg.menuVr && which != 1)) && g_cfg.firstPerson && in.eyesValid && haveAvatar && !g_manualCinema && !held && !carried && !stateMenu && !hellpod &&
            (state == HF_STATE_SHIP || state == HF_STATE_MISSION) && g_cameraObj && GraphicsTwoEyes() && !GraphicsBusy();
        if (inWorld && !g_menuEyeOk && g_avatar.head >= 0 && BodyNodeWorld(g_avatar.head, &g_menuEye, NULL))
        {
            /* (a menu that was up before any play: from the head bone) */
            V3 ahead = WorldDir(headFwdLocal);
            g_menuEye = g_menuEye + Norm({ahead.x, ahead.y, 0}, {1, 0, 0}) * g_cfg.eyeForward + V3{0, 0, g_cfg.eyeUp + (BodyShare() == 1 ? g_lift : 0)};
            g_menuEyeOk = true;
        }
        memcpy(g_game, game, sizeof g_game);
        g_world = world;
        g_cameraUnit = cameraUnit;
        uint32_t unit = 0;
        uintptr_t camera = 0;
        bool sceneAround = sceneWanted && !held && in.eyesValid && !GraphicsBusy();
        /* a film through the game's own camera: drawn with that camera's object - found here, only read, where play has not yet */
        uintptr_t filmCam = 0;
        if (film && !sceneAround && !held && in.eyesValid && !GraphicsBusy() && Len(gamePos) > 0.01f)
        {
            FindCameraQuietly(cameraUnit, now0);
            filmCam = GameVrCameraObject();
        }
        bool filmAround = filmCam != 0, sceneNow = sceneAround || filmAround;
        /* (the title: the VR camera's object not found yet, nor its type, which the second camera's is told by - the scene's own
         * camera is one of the kind) */
        if (!g_cameraTag && (sceneAround || filmAround)) g_hf->read(sceneAround ? sceneCam : filmCam, &g_cameraTag, 4);
        /* where the game's picture is drawn from: its camera's own node (as the renderer has it), else its unit's root */
        V3 viewAt = gamePos, viewFwd = gameForward, viewRight = {game[0], game[1], game[2]}, viewUp = {game[6], game[7], game[8]};
        {
            float cm[16];
            uintptr_t co = GameVrCameraObject();
            if (co && CameraWorldPose(co, cm) && Len({cm[4], cm[5], cm[6]}) > 0.5f)
            {
                viewAt = {cm[12], cm[13], cm[14]};
                viewFwd = Norm({cm[4], cm[5], cm[6]}, gameForward);
                viewRight = Norm({cm[0], cm[1], cm[2]}, viewRight);
                viewUp = Norm({cm[8], cm[9], cm[10]}, viewUp);
            }
        }
        /* (a scene in a world of its own - the jump between planets - has its second camera made in that world) */
        void* drawWorld = sceneAround && sceneWorld ? sceneWorld : (void*)world;
        bool around = EyesFrame(drawWorld, (inWorld && g_menuEyeOk) || sceneNow, false, &unit, &camera);
        EyesSceneWant(sceneNow, sceneAround ? sceneCam : filmCam);
        {
            static int kind; /* 1 a scene's camera, 2 a film's (a new kind: faced anew) */
            int now = sceneAround ? 1 : filmAround ? 2 : 0;
            if (now != kind)
            {
                LOG("scene: %s", now == 1 ? "the game's own camera draws its world: shown around you from its place" : now == 2 ?
                    "a film through the game's camera: shown around you from its place" : "over: the mod's own view again");
                g_sceneAligned = false;
                kind = now;
            }
            g_sceneMode = sceneNow;
        }
        if (around)
        {
            /* The hellpod's loadout (14): the eye where the game's own camera is - outside the pod, as the flat game shows it -
             * not on the Helldiver's head inside it (the user: "inside the hellpod is not a nice view, show the default ship
             * view instead"). Walking to the pod stays first person. */
            static bool podView;
            bool pod = which == 14 && Len(gamePos) > 0.01f && !sceneNow;
            if (pod && !podView) LOG("loadout: the eye at the game's own camera, outside the hellpod");
            if (!pod && podView && g_passValid) LOG("loadout: the eye on the Helldiver's head again");
            bool wasPod = podView;
            podView = pod;
            if (pod) g_menuEye = gamePos;
            else if (g_passValid && !sceneNow) g_menuEye = g_passAnchor;
            if (sceneAround)
            {
                /* the scene camera's place (its pose: rows right, forward, up, then the place); your ahead turned to where it
                 * looks as the scene begins, and yours from then on: its own turns never turn you */
                V3 at = {scenePose[12], scenePose[13], scenePose[14]}, ahead = Norm({scenePose[4], scenePose[5], 0}, {1, 0, 0});
                if (!g_sceneAligned)
                {
                    V3 b = B(headFwdLocal);
                    g_yaw = WrapRad(atan2f(ahead.y, ahead.x) - atan2f(b.y, b.x));
                    g_sceneAligned = true;
                    LOG("scene: from %.1f %.1f %.1f, facing %.0f deg as it looks (camera %p, %s viewport)", (double)at.x, (double)at.y, (double)at.z,
                        (double)(atan2f(ahead.y, ahead.x) / kDeg), (void*)sceneCam, sceneMainViewport ? "the main" : "another");
                }
                g_menuEye = at;
            }
            else if (filmAround)
            {
                /* the game's camera's place; your ahead turned to where it looks as the film begins and at each of its cuts (more
                 * than 4 m or 45 degrees in one frame) - its own turns in between never turn you */
                V3 ahead = Norm({viewFwd.x, viewFwd.y, 0}, {1, 0, 0});
                float look = atan2f(ahead.y, ahead.x);
                static V3 lastAt;
                static float lastLook;
                bool cut = g_sceneAligned && (Len(viewAt - lastAt) > 4 || fabsf(WrapRad(look - lastLook)) > 45 * kDeg);
                if (!g_sceneAligned && wasPod) g_sceneAligned = true; /* (READY UP: the loadout's eye was there already, your ahead too) */
                else if (!g_sceneAligned || cut)
                {
                    V3 b = B(headFwdLocal);
                    g_yaw = WrapRad(look - atan2f(b.y, b.x));
                    g_sceneAligned = true;
                    static int logs;
                    if (logs++ < 60)
                        LOG("film: from %.1f %.1f %.1f, facing %.0f deg as the game's camera looks%s (%s)", (double)viewAt.x, (double)viewAt.y, (double)viewAt.z,
                            (double)(look / kDeg), cut ? ", a cut" : "", film == FILM_CARRIED ? "the Pelican" : film == FILM_READY ? "the pod" : film == FILM_SUMMARY ?
                            "the mission's summary" : "the walk into the pod");
                }
                lastAt = viewAt;
                lastLook = look;
                g_menuEye = viewAt;
            }
            g_eye = g_menuEye + Lean(hp, headFwdLocal, !sceneNow);
            g_head = hp;
            fov = HeadsetFov(in);
            /* one picture for both eyes: as far to either side as the outer one sees, up and down as both do */
            Span s[2];
            bool own = g_cfg.trimViews && EyeReach(in, s);
            if (own) { s[0].l = s[0].r = fmaxf(fmaxf(s[0].l, s[0].r), fmaxf(s[1].l, s[1].r)); push.spans = true; push.span[0] = push.span[1] = s[0]; }
            PlaceRightCamera(unit, camera, in.head, fov, g_cfg.nearClip, sceneAround ? sceneCam : filmCam, (uintptr_t)drawWorld, own ? s : NULL);
            push.both = true;
        }
        /* The war table: the real one stands in the ship, its globe a hologram over it - with the eye on the Helldiver's
         * own head as the game leans him over the table, it is right in front of you, with its rings and markers. The
         * game's cards (what is chosen, the briefings, the prompts) stand before you as a sheet of light, see-through: the
         * game's HUD layer alone (hud.cpp HUD_WHOLE, 0.37), the real globe through it. (Up to 0.32 the eye stayed where the
         * head was before the lean, behind the Helldiver's own back, and a 2 m screen stood between you and the globe; the
         * user: "make the war table more immersive". 0.33 to 0.36 showed the game's whole picture as a console, its own small
         * globe and all; the user: "It still spawns a floating window".) The game's own view of it is no place to stand in
         * instead: the 0.35 lab found it a telephoto (20 degrees high) from the balcony 7.5 m behind the Helldiver - from
         * there its picture is a small inset over a far table. */
        {
            bool wasTable = g_warTable, table = around && which == 15 && !sceneNow;
            g_warTable = table;
            if (table && (!wasTable || g_sheetMoved))
            {
                V3 flat = Norm({headFwdLocal.x, 0, headFwdLocal.z}, {0, 0, -1});
                g_cinemaW = g_sheetWidth;
                g_cinemaScreen = FacingEye(hp + flat * g_sheetAhead + V3{0, -g_sheetBelow, 0}, hp);
                XrSetCinema(g_cinemaScreen, CinemaWidth());
                if (!wasTable) LOG("war table: the globe in front of you, the game's cards %s", HudSeeThrough() ? "a sheet over it" : "on a console (its HUD layer is not see-through)");
                g_sheetMoved = false;
            }
            else if (!table && wasTable) ScreenAhead(hp, headFwdLocal);
        }
        TableHand(in, g_warTable && menuInput == 1, Norm(LocalDir(viewRight), {1, 0, 0}), Norm(LocalDir(viewUp), {0, 1, 0}), now0, (float)Clampf((float)dt, 0, 0.1f));
        g_menuFrames++;
        g_menuInWorld += around;
        g_menuBody += around && g_passValid;
        g_menuAround = around;
        /* while the game only loads (a world being swapped in, the title, the launch, the flight home) and nothing of its world
         * can be shown around you, its picture is a console below the eyes in the dark - not a cinema screen */
        {
            static bool wasConsole;
            bool console = !around && !menuUp && !g_manualCinema && (held || carried || state == HF_STATE_PREPARE_MISSION || state == HF_STATE_PREPARE_SHIP || state == HF_STATE_TITLE);
            float fdt = (float)Clampf((float)dt, 0, 0.1f);
            if (console != wasConsole)
            {
                if (console) g_cinemaW = 0.70f;
                else ScreenAhead(hp, headFwdLocal);
                LOG("cinema: the game's picture %s", console ? "a console below your eyes (it loads)" : "the screen again");
            }
            if (console) ConsoleFollow(hp, headFwdLocal, fdt, !wasConsole);
            else if (!around || (sceneNow && menuUp)) CinemaFollow(hp, headFwdLocal, now0, fdt); /* (a menu over a scene: before you) */
            wasConsole = console;
        }
        g_passValid = false;
        MeleeEnd();
        g_commandWheel = false;
        SwitchesTick(SwitchesIn());
        /* the worlds swapping or loading right after a scene: its last picture stays around you, the console not shown (0.36 showed
         * the game's loading picture as a small console there; the user: "sometimes it goes back to a small floating screen") */
        static double sceneSeenAt = -10;
        static bool keep;
        if (sceneNow && around) sceneSeenAt = now0;
        /* (only where a scene hands over to the swap at once, its picture still up - the lab's failed mission had a moment of play
         * between, the picture gone, and nothing to show; at most 12 s) */
        bool keepable = !sceneNow && !menuUp && !g_manualCinema && (held || state == HF_STATE_PREPARE_MISSION || state == HF_STATE_PREPARE_SHIP);
        if (!keepable || now0 - sceneSeenAt > 12) keep = false;
        else if (!keep && now0 - sceneSeenAt < 0.5) keep = true;
        {
            static bool kept;
            static int logs;
            if (keep != kept && logs++ < 40) LOG("scene: %s", keep ? "its last picture kept around you while the game swaps its worlds" : "no picture kept");
            kept = keep;
        }
        XrKeepAround(keep);
        XrHideScreen((sceneNow && around && !menuUp) || keep);
        StereoProbeSet(false, 0, 0);
        /* (0.42) over a scene around you - the mission's summary - only what is written, as at the war table: the game's whole picture and
         * the dark plate behind it stood before the view you were to see ("get rid of the floating square background") */
        bool sheet = around && HudSeeThrough() && (g_warTable || (sceneNow && menuUp));
        HudLayer(!around ? HUD_LEAVE : sheet ? HUD_WHOLE : HUD_HIDE);
        EyesTurn(EyeCam());
        RateFrame(false, NULL, NULL, NULL);
        XrPushRenderPose(in.head, fov, true, push);
        {
            float w, h;
            CinemaSize(&w, &h);
            NoticeFrameAround(g_cinemaScreen, w, h, around && !sheet);
        }
        XrSetLaser(false);
        XrSetPanelPose(false, {}, 0);
        if (!cinemaKeysReleased)
        {
            InputReleaseAll();
            cinemaKeysReleased = true;
            g_aDownAt = -1;
            g_aHolding = false;
            g_vcx = g_vcy = -1;
            g_xHolding = g_mapHeld = g_sprint = false;
            g_throw.active = false;
        }
        if (menuInput == 2)
        {
            InputHold(g_cfg.keyFire, R.trigger > 0.55f || R.button1);
            InputHold(VK_RBUTTON, R.squeeze > 0.6f && fabsf(R.stick.y) < 0.5f);
            if (R.button2 && !g_prev.hand[1].button2)
            {
                InputHold(g_cfg.keyStratagem, false);
                InputHold(g_cfg.keySprint, false);
                InputTap(g_cfg.keyMenu, 80);
            }
            const float dead = 0.5f;
            bool zoomStick = R.squeeze > 0.6f;
            InputHold(g_cfg.keyForward, !zoomStick && R.stick.y > dead);
            InputHold(g_cfg.keyBack, !zoomStick && R.stick.y < -dead);
            InputHold(g_cfg.keyRight, !zoomStick && R.stick.x > dead);
            InputHold(g_cfg.keyLeft, !zoomStick && R.stick.x < -dead);
            InputHold(g_cfg.keyInteract, L.trigger > 0.5f);
            static double nextWheel;
            if (zoomStick && fabsf(R.stick.y) > 0.5f && now0 >= nextWheel) { InputWheel(R.stick.y > 0 ? 1 : -1); nextWheel = now0 + 0.12; }
            StickCursor(L, dt);
        }
        KeepWindowSize();
        PanelTick(PanelInput());
        StratTick(StratInput());
        StratTerminalKeys(StratInput(), false);
        StimHold(false);
        CarryFrame(0); /* (seen from outside in a scene: as the game has him) */
        LearnAndSteer(gameYaw, gamePitch, gameYaw, gamePitch, false, g_cfg.mouseGain);
        g_prev = in;
        return;
    }

    /* play: no scene around you, the picture never hidden */
    if (g_sceneMode) { g_sceneMode = false; g_sceneAligned = false; LOG("scene: over (play)"); }
    EyesSceneWant(false, 0);
    XrHideScreen(false);
    XrKeepAround(false);
    /* turning (right stick; in the stratagem menu its flicks are arrows) */
    float turn = StratOpen() || StickTaken() ? 0.0f : R.stick.x;
    if (g_cfg.turnMode == 0)
    {
        if (fabsf(turn) > 0.7f && g_snapArmed) { g_yaw -= (turn > 0 ? 1 : -1) * g_cfg.snapDeg * kDeg; g_snapArmed = false; XrHaptic(1, 0.1f, 0.02f); g_chestInit = false; }
        if (fabsf(turn) < 0.3f) g_snapArmed = true;
    }
    else if (fabsf(turn) > 0.2f)
        g_yaw -= turn * g_cfg.smoothDegPerSec * kDeg * (float)Clampf((float)dt, 0.001f, 0.1f);
    g_yaw = WrapRad(g_yaw);

    g_passAnchor = RideCarry(g_passAnchor);
    TurnWithCar(headFwdLocal); /* (as far as it turned since the body pass) */

    /* the body */
    bool haveBody = BodyRefresh(world, gamePos);
    V3 root = gamePos, headBone;
    M3 rootRot = {{{0, -1, 0}, {1, 0, 0}, {0, 0, 1}}};
    bool haveRoot = haveBody && BodyNodeWorld(0, &root, &rootRot);
    V3 viewFwd = WorldDir(headFwdLocal);
    V3 flatFwdWorld = Norm({viewFwd.x, viewFwd.y, 0}, {1, 0, 0});

    /* the eye: the body pass's (this frame's body, before the scene update) when it ran, else found here. A missed
     * read keeps first person for up to half a second on the last anchor rather than dropping to the game camera. */
    V3 anchor = gamePos;
    /* the drop in VR: the eye where the game's camera is (outside the pod), turned with your head - its own turns (the
     * pod tumbling) never move your view; it starts looking where the game's camera looks */
    static bool wasDrop3d;
    g_dropVr = drop3d;
    if (drop3d && !wasDrop3d)
    {
        V3 b = B(headFwdLocal);
        g_yaw = WrapRad(gameYaw - atan2f(b.y, b.x));
        static int logs;
        if (logs++ < 40) LOG("drop: in VR from the game's camera (drop_3d), facing where it looks");
    }
    wasDrop3d = drop3d;
    bool person1 = g_cfg.firstPerson && !drop3d;
    bool bodyFresh = person1 && haveRoot && g_avatar.head >= 0 && BodyNodeWorld(g_avatar.head, &headBone, NULL);
    bool usedPass = g_passValid && person1 && haveRoot;
    if (usedPass) anchor = g_passAnchor;
    else if (bodyFresh) anchor = EyeAnchor(root, rootRot, headBone, flatFwdWorld);
    else if (person1 && now0 - g_lastFirstPerson < 0.5) anchor = g_lastAnchor;
    bool firstPerson = usedPass || bodyFresh || (person1 && now0 - g_lastFirstPerson < 0.5);
    if (usedPass || bodyFresh) { g_lastAnchor = anchor; g_lastFirstPerson = now0; }
    if (usedPass) CheckArmsSurvived();
    RideSee(state == HF_STATE_MISSION && !hellpod && bodyFresh && !StratOpen() && !TerminalActive(), root, rootRot, headBone, now0);
    g_passValid = false;
    RideGameCamera(gamePos);
    bool behind = firstPerson && RideBehind(), inBody = firstPerson && !behind;
    bool apartView = !inBody || g_ride.what; /* (the eye is not the Helldiver's: what it looks at the game's camera sees the same way) */
    V3 lean = Lean(hp, headFwdLocal, inBody);
    g_eye = anchor + lean;
    g_head = hp;
    /* Dark only where the eye has gone into something and would see through it (0.35.1). Never for leaning (0.34 darkened
     * when the head leaned past the body's reach: 13 times in one mission, at terminals and beacons), never for a knock-down
     * (0.35 darkened each ragdoll; the user: "is not that, is when the camera goes through another model and can see through
     * it - everything going black is not a good vr experience"): a ragdoll is first person, as the game throws you.
     *   in a model     the game's depth says the eye pressed into something not of the Helldiver and went on through it
     *                  (UpdateThrough, above)
     *   in the ground  the eye stops 8 cm over the feet; only the head pushed 10 cm further makes it dark */
    {
        static float blind;
        float want = 0;
        const char* why = NULL;
        bool onFoot = state == HF_STATE_MISSION && haveAvatar && !g_ride.what && !behind && !hellpod && !g_dropVr && !g_cinema;
        if (onFoot && inBody)
        {
            /* the ground under the Helldiver: its feet - or, where an animation has its root far over its head, under the head */
            V3 hb;
            float ground = avatarRoot.z;
            if (g_avatar.head >= 0 && BodyNodeWorld(g_avatar.head, &hb, NULL)) ground = fminf(ground, hb.z - 0.20f);
            float floorZ = ground + 0.08f, under = floorZ - g_eye.z;
            if (under > 0) { g_eye.z = floorZ; if (under > 0.10f) { want = fmaxf(want, (under - 0.10f) / 0.08f); why = "the head pushed into the ground"; } }
        }
        /* (not while the Helldiver is low - a dive, prone: the ground then fills the view a few cm off as the eye slides along it, and
         * the user's 0.36 mission took two dives for "in a model"; the ground has its own rule above) */
        V3 hbp;
        bool standing = g_avatar.head >= 0 && BodyNodeWorld(g_avatar.head, &hbp, NULL) && hbp.z - avatarRoot.z > 1.0f;
        bool probing = g_cfg.blindSurfaces && (state == HF_STATE_MISSION || state == HF_STATE_SHIP) && haveAvatar && !g_ride.what && !behind && !hellpod && !g_dropVr && !g_cinema && inBody && standing;
        StereoProbeSet(probing, g_zNear, g_zFar);
        if (probing && UpdateThrough(now0, g_eye, WorldDir(headFwdLocal))) { want = 1; why = "in a model"; }
        want = Clampf(want, 0, 1);
        blind += (want - blind) * (want > blind ? 0.45f : 0.25f);
        if (blind < 0.02f) blind = 0;
        XrSetBlind(blind);
        static int logs;
        static bool wasBlind;
        if ((blind > 0.5f) != wasBlind && logs++ < 60) LOG("eye: %s", blind > 0.5f ? (why ? why : "dark") : "the view again");
        wasBlind = blind > 0.5f;
    }

    /* the camera at the head - one picture (stereo=2 makes each eye's from it and its depth: stereo.cpp) - or, the game
     * drawing both eyes (stereo=1, eyes.cpp), at the left eye, a second camera at the right */
    memcpy(g_game, game, sizeof g_game);
    g_world = world;
    g_cameraUnit = cameraUnit;
    bool marked = MarkThisFrame();
    uint32_t rightUnit = 0;
    uintptr_t rightCamera = 0;
    float eyeHalf = XrEyeHalf();
    bool depth = !marked && XrActive() && GraphicsTwoEyes() && !GraphicsBusy();
    /* (stereo=3, aiming down a sight: what the made eye cannot know is the gun's own side, right before it - see g_aimPolicy) */
    int policy = g_aimPolicy >= 0 ? g_aimPolicy : g_cfg.fastAim;
    int aiming = g_cfg.stereo == 3 && depth && policy ? AimingEye(WorldPoint(hp), WorldDir(QRot(ToQ(in.head.orientation), {1, 0, 0})), eyeHalf / g_cfg.worldScale, now0) : -1;
    bool both = EyesFrame((void*)world, (g_cfg.stereo == 1 || (aiming >= 0 && policy == 3)) && depth, true, &rightUnit, &rightCamera);
    if (!both && g_cfg.menuVr && g_cfg.stereo != 1 && GraphicsTwoEyes()) EyesPrepare((void*)world); /* (ready for a menu: it takes ten frames) */
    g_menuAround = false;
    NoticeFrameAround(g_cinemaScreen, 0, 0, false);
    /* (stereo=3) one eye a frame, by turns: the same camera at the one eye, then at the other - to the game a camera that moves 6 cm
     * from side to side, its movement vectors true from each picture to the next */
    static int drawnEye, nextEye, inRow;
    static uint32_t turnNo;
    XrPaceHeavy(g_cfg.stereo == 3 && both);
    if (g_cfg.stereo == 3 && XrFrameGenOn() && !strcmp(XrFrameGenName(), "OFXR Bridge"))
    {
        static bool told;
        if (!told) { told = true; LOG("eyes: fast 3D with %s: it makes pictures from the game's DLSS motion, which fast 3D bends: 3D on or off suits it", XrFrameGenName()); Notice("fast 3D and OFXR Bridge", "3D on or off suits it better"); }
    }
    bool turns = g_cfg.stereo == 3 && depth && !both;
    if (turns && aiming >= 0 && policy == 2) drawnEye = nextEye = aiming, inRow = 0;
    else if (turns && aiming >= 0 && policy == 1)
    {
        static uint32_t k;
        drawnEye = k % 3 == 2 ? 1 - aiming : aiming;
        if (++inRow >= XrFramesPerShown()) { k++; inRow = 0; }
        nextEye = k % 3 == 2 ? 1 - aiming : aiming;
    }
    else if (turns)
    {
        /* Not left, right, left, right for good: the engine moves what it draws a little each frame - the clouds by sixteen places, DLSS's
         * picture by a part of a pixel - and an eye that has only every second of those never gets the others (lines in a still sky: the
         * 0.39 lab). After sixteen the one that just had its turn has another, and so the other half of them. */
        auto eyeOf = [](uint32_t n) { return (int)((n ^ (n >> 4)) & 1); };
        drawnEye = eyeOf(turnNo);
        if (++inRow >= XrFramesPerShown()) { turnNo++; inRow = 0; }
        nextEye = eyeOf(turnNo);
    }
    /* each eye's picture only as far as that eye sees (trim_views): the HUD's layer, laid over a picture whose middle is not straight
     * ahead, would stand elsewhere in each eye, so it is taken off and shown over the view (HUD_OVER) - once it is known that it can be */
    Span own[2];
    bool twoEyes = both || turns, trusted = HudTrusted(), lop = twoEyes && trusted && g_cfg.trimViews && EyeReach(in, own), over = lop || (turns && trusted);
    /* The markers on the HUD's layer - pings, names, what lies on the ground to pick up - the game placed during its update, for its
     * camera as the last render step left it: by turns the other eye's, a frame ago. Laid over the view from where the head is now,
     * they jumped by the eyes' distance each frame and trailed each move of the head (the user, 0.39: "The UI indicators on the floor
     * for weapons, ammo, siringes, granades, flickers with motion"). So the layer goes with that camera (xr.cpp MidLayers) - also with
     * 3D off now: taken off the picture, it stays on what it marks while the head moves. */
    bool hudCam = g_camTick == g_tickNo - 1 && g_camFov > 0 && !g_camMarked && !marked;
    XrPosef hudPose = g_camPose;
    float hudFov = g_camFov;
    int hudEye = g_camEye;
    bool hudLop = g_camLop;
    Span hudSpan = g_camSpan;
    over = over || (trusted && g_cfg.hud != HUD_GAME);
    HudLayer(over ? HUD_OVER : g_cfg.hud != HUD_GAME || (twoEyes && !trusted) ? HUD_LIFT : HUD_LEAVE);
    SetCamera(both ? Beside(in.head, -eyeHalf) : turns ? Beside(in.head, drawnEye ? eyeHalf : -eyeHalf) : in.head, marked);
    float fov = ApplyCameraOptics(cameraUnit, in, firstPerson, lop ? &own[turns ? drawnEye : 0] : NULL);
    g_camFov = fov;
    g_camEye = turns ? drawnEye : -1;
    g_camLop = lop && g_lopKeep && g_objLop;
    if (g_camLop) g_camSpan = own[turns ? drawnEye : 0];
    if (both) PlaceRightCamera(rightUnit, rightCamera, Beside(in.head, eyeHalf), 0, 0, 0, 0, lop ? &own[1] : NULL);
    PushInfo push = Push(in, marked);
    push.both = both;
    push.hudCam = hudCam; push.hudPose = hudPose; push.hudFov = hudFov; push.hudEye = hudEye; push.hudLop = hudLop; push.hudSpan = hudSpan;
    Q hr = ToQ(in.head.orientation);
    push.right = WorldDir(QRot(hr, {1, 0, 0}));
    push.up = WorldDir(QRot(hr, {0, 1, 0}));
    push.ahead = WorldDir(QRot(hr, {0, 0, -1}));
    push.at = WorldPoint(hp);
    push.eye = turns ? drawnEye : -1;
    if ((turns || g_labTruth) && !marked) BodyNear(&push.bodies);
    {
        int fw, fh;
        XrFrameSize(&fw, &fh);
        Span one = SpanOf(fov, fw > 0 && fh > 0 ? (float)fw / (float)fh : 1);
        EyeCam cam;
        cam.eye = push.eye;
        cam.next = turns ? nextEye : -1;
        cam.apart = lop;
        cam.known = !both && !marked;
        cam.right = push.right; cam.up = push.up; cam.ahead = push.ahead;
        cam.at = push.at + push.right * ((turns ? drawnEye ? eyeHalf : -eyeHalf : 0) / g_cfg.worldScale);
        cam.span = lop ? own[turns ? drawnEye : 0] : one;
        cam.bodies = push.bodies;
        EyesTurn(cam);
        StereoPlanes(g_zNear, g_zFar);
        RateFrame(XrActive() && !marked, lop ? &own[0] : NULL, lop ? &own[1] : NULL, &one);
    }
    push.spans = lop;
    if (lop) memcpy(push.span, own, sizeof own);
    XrPushRenderPose(in.head, fov, false, push);
    if (state == HF_STATE_MISSION) SizeDownNow(now0);
    V3 f = viewFwd;

    ThrowTick(gameYaw, gamePitch);
    for (int h = 0; h < 2; h++) NoteVelocity(h, in.hand[h].valid ? WorldDir(in.hand[h].gripVelocity) : V3{0, 0, 0});

    /* locomotion (not while the stratagem menu is open: the game reads W A S D as code arrows then) */
    /* Nothing in the hands for a second in a mission: at a vehicle's, a mech's or a mounted gun's controls. The stick drives by
     * the keys W A S D, as they are, and the left trigger is the game's aim key (a mech's other arm). */
    bool seated;
    {
        static double emptySince = -1;
        static bool was;
        if (state != HF_STATE_MISSION || hellpod || g_selection != 0 || StratOpen() || TerminalActive()) emptySince = -1;
        else if (emptySince < 0) emptySince = now0;
        seated = emptySince >= 0 && now0 - emptySince > 1;
        static int logs;
        if (seated != was && logs++ < 60)
        {
            V3 hb = root;
            bool head = haveRoot && g_avatar.head >= 0 && BodyNodeWorld(g_avatar.head, &hb, NULL);
            LOG("hands: %s; the game's camera %.1f m from your eye, the head bone %.2f m over the feet, going %.1f m/s", seated ?
                "empty for a second (a vehicle, a mech, a mounted gun?): the stick drives as W A S D, the left trigger is the aim key" : "in use again",
                (double)Len(gamePos - g_eye), head ? (double)(hb.z - root.z) : -1.0, (double)rootSpeed);
        }
        was = seated;
    }
    bool vehicle = g_ride.what >= RIDE_MECH, driver = g_ride.what == RIDE_CAR && g_ride.driver;
    seated |= vehicle;
    g_straight = seated;
    TurnStick(L, gameYaw, f, now0);
    if (driver) DriveCar(in, menuInput == 1, now0);
    else if (!TerminalTaken()) WalkKeys(!StratOpen() && !(g_cfg.walkStick && menuInput == 1 && !g_straight)); /* (W A S D are a terminal's arrows too) */
    float mag = sqrtf(L.stick.x * L.stick.x + L.stick.y * L.stick.y);
    /* (the click held: the flashlight, and the running as it was) */
    static double clickAt[2];
    static bool ranBefore, clickHeld[2];
    for (int h = 0; h < 2; h++)
        if (in.hand[h].stickClick && !g_prev.hand[h].stickClick) { clickAt[h] = now0; clickHeld[h] = false; }
    bool heldLeft = L.stickClick && !clickHeld[0] && now0 - clickAt[0] > 0.45, heldRight = R.stickClick && !clickHeld[1] && now0 - clickAt[1] > 0.45;
    /* RUNNING always: the stick pushed far runs; a click walks, until the stick is let go; firing, a throw, the stratagems, a
     * terminal stop it for a moment (they need the aim key, which running lets go) */
    static bool walking, walkedBefore;
    static double runRests;
    if (L.stickClick && !g_prev.hand[0].stickClick) { ranBefore = g_sprint; g_sprint = !g_sprint; walkedBefore = walking; walking = !walking; }
    if (heldLeft)
    {
        clickHeld[0] = true;
        walking = walkedBefore;
        g_sprint = ranBefore;
        XrHaptic(0, 0.5f, 0.06f);
        OptionNextQuiet(OPT_FLASHLIGHT);
    }
    if (heldRight)
    {
        static int last = LASER_GAME;
        clickHeld[1] = true;
        if (g_cfg.laser) last = g_cfg.laser;
        XrHaptic(1, 0.5f, 0.06f);
        OptionSet(OPT_LASER, g_cfg.laser ? LASER_NONE : last);
    }
    if (state == HF_STATE_MISSION && g_selection >= 1 && g_selection <= 3) WeaponsFlashlight(g_cfg.flashlight != 0);
    if (mag < 0.2f || driver) g_sprint = false;
    if (g_cfg.run == RUN_ALWAYS)
    {
        if (mag < 0.2f) walking = false;
        if (R.trigger > 0.25f || g_throw.active || StratOpen() || TerminalActive() || g_selection > 3) runRests = now0 + 0.6;
        g_sprint = mag > 0.8f && !walking && now0 >= runRests && !driver && !seated;
    }
    /* a key held down to run is held; one pressed to run is pressed once (the game runs until you stop) */
    static bool ran;
    if (g_cfg.keySprint.how == HOW_HOLD || driver) InputHold(g_cfg.keySprint, g_sprint && !driver);
    else if (g_sprint && !ran) InputTap(g_cfg.keySprint, 120);
    ran = g_sprint;

    /* buttons: A dive, B reload, Y interact (held: pick up, use; held still: the stim), right stick click weapons,
     * right stick down crouch, up ping; X the grenade (below).
     * A: a tap dives, as it is let go; held past a quarter of a second, the game's climb key is held for as long as A is -
     * the jump pack (it charges while held, as on the keyboard), or a climb the game's auto-climb does not take. Nothing
     * held that key on foot before 0.33.1: the user "didn't manage to use the jump pack". */
    if (driver) { InputHold(g_cfg.keyClimb, R.button1); g_aDownAt = -1; } /* (the hand brake) */
    else
    {
        if (R.button1 && !g_prev.hand[1].button1) g_aDownAt = now0;
        if (R.button1 && g_aDownAt >= 0 && !g_aHolding && now0 - g_aDownAt >= 0.25)
        {
            g_aHolding = true;
            InputHold(g_cfg.keyClimb, true);
            XrHaptic(1, 0.25f, 0.04f);
            static int logs;
            if (logs++ < 20) LOG("jump: A held: the climb key held (the jump pack)");
        }
        if (!R.button1 && g_aDownAt >= 0)
        {
            if (g_aHolding) InputHold(g_cfg.keyClimb, false);
            else if (!TerminalActive()) { InputTap(g_cfg.keyDive, 80); g_physCrouch = false; }
            g_aDownAt = -1;
            g_aHolding = false;
        }
    }
    if (R.button2 && !g_prev.hand[1].button2) InputTap(g_cfg.keyReload, 80);
    static double yDownAt;
    static bool stimReady, stimUsed;
    if (L.button2 && !g_prev.hand[0].button2) { yDownAt = now0; stimReady = stimUsed = false; }
    if (!L.button2) stimReady = false;
    /* interact: held while Y is, a tap for at least 0.12 s. The game offers what its camera points at, and that is the gun's way while
     * one is out (a shell would not go into the artillery, a terminal not be taken, with the gun held low): so Y first turns it to the
     * spot two metres ahead of your eyes - it stands behind the Helldiver - and the key goes down once it is there, at the latest after
     * 0.4 s, also when Y was let go by then. It stays with your view while Y is held and a moment longer. */
    static bool useAsked, useDown;
    static double useSince;
    bool yHeld = !TerminalActive() && L.button2 && !stimUsed;
    if (yHeld && !g_prev.hand[0].button2) useAsked = true;
    /* (0.42) The free hand stretched out - or down to the ground - and closed: what it reaches for is used, as Y does with what you look at,
     * for as long as it stays closed: a sample or a magazine picked up, a button, a lever, a valve. Where there is nothing to use, nothing happens. */
    static bool reachWas;
    if (g_handOut && (L.squeeze < 0.35f || !L.valid || TerminalActive() || StratOpen() || g_twoHand)) g_handOut = false;
    bool reaching = g_handOut && !TerminalActive();
    if (reaching && !reachWas)
    {
        useAsked = true;
        yDownAt = now0;
        XrHaptic(0, 0.25f, 0.03f);
        static int logs;
        if (logs++ < 20) LOG("interact: the free hand reaches out and closes");
    }
    reachWas = reaching;
    yHeld |= reaching;
    if (TerminalActive() || stimUsed) useAsked = false;
    V3 useDir = apartView ? f : Norm(g_eye + f * 2.0f - gamePos, f);
    if (reaching && !apartView) { V3 hw = WorldPoint(ToV(L.grip.position)); useDir = Norm(hw + (hw - g_eye) * 0.5f - gamePos, useDir); }
    float offUse = acosf(Clampf(Dot(useDir, gameForward), -1, 1)) / kDeg;
    if (useAsked && (offUse < 6 || g_ride.what || now0 - yDownAt > 0.4))
    {
        useAsked = false;
        useDown = true;
        useSince = now0;
        static int logs;
        if (logs++ < 40) LOG("interact: E %.2f s after Y, the game's camera %.0f deg off the spot you look at", now0 - yDownAt, (double)offUse);
    }
    if (useDown && !yHeld && (now0 - useSince > 0.12 || stimUsed)) useDown = false;
    if (yHeld || useAsked || useDown) g_useAt = now0;
    g_useAim = now0 - g_useAt < 0.35;
    if (!TerminalTaken()) InputHold(g_cfg.keyInteract, useDown);
    if (L.button2 && !stimReady && !stimUsed && now0 - yDownAt >= g_cfg.stimHoldS) { stimReady = true; XrHaptic(0, 0.35f, 0.05f); }
    /* the stim goes in when the hand comes to the body with it - not when it was there already as Y was held (0.18: a Y
     * held at a terminal, hands at the chest, used a stim) */
    bool against = stimReady && L.valid && AgainstBody(ToV(L.grip.position), hp, Norm({headFwdLocal.x, 0, headFwdLocal.z}, {0, 0, -1}));
    static bool stimAway;
    if (!stimReady) stimAway = false;
    else if (!against) stimAway = true;
    if (against && stimAway)
    {
        InputHold(g_cfg.keyInteract, false);
        InputTap(g_cfg.keyStim, 80);
        g_stimAt = now0;
        StimUsed();
        XrHaptic(0, 0.9f, 0.18f);
        stimReady = false;
        stimUsed = true;
        LOG("stim: used (the left hand against the body)");
    }
    bool syringe = StimHold(stimReady); /* (the game's own, once learnt; the picture until then) */
    /* (what of him is drawn: in his head, on foot or in a seat, in play; from outside all of him) */
    CarryFrame(inBody && !g_cinema && !drop3d && !hellpod && state == HF_STATE_MISSION ? (g_cfg.handsOnly ? 2 : g_cfg.hideBack ? 1 : 0) : 0);
    ShowStim(stimReady && !syringe, L, hp);
    /* the right stick's click, as it is let go (held: the laser, above): the next weapon - the primary, the secondary, the support weapon once you have one, the
     * primary again (0.13 went between the first two only, and a support weapon put away never came back). A support
     * weapon that is gone (used up, dropped) does not answer its key: 0.6 s later the primary instead. */
    {
        static int asked;
        static double askedAt;
        bool clicked = !R.stickClick && g_prev.hand[1].stickClick && !clickHeld[1];
        if (clicked && g_emptyHand) EmptyHand(false, "the stick's click");
        else if (clicked)
        {
            int next = g_selection == 1 ? 2 : g_selection == 2 && g_slotEntity[3] ? 3 : 1;
            InputTap(next == 1 ? g_cfg.keyPrimary : next == 2 ? g_cfg.keySecondary : g_cfg.keySupport, 80);
            asked = next;
            askedAt = now0;
            XrHaptic(1, 0.4f, 0.04f);
        }
        if (asked && now0 - askedAt > 0.6)
        {
            if (asked == 3 && g_selection != 3)
            {
                g_slotEntity[3] = 0;
                InputTap(g_cfg.keyPrimary, 80);
                LOG("weapons: the support weapon did not come out (gone?); the primary");
            }
            asked = 0;
        }
    }
    if (g_sprint) g_physCrouch = false;
    static bool crouchArmed = true;
    if (R.stick.y < -0.75f && fabsf(R.stick.x) < 0.5f && crouchArmed && !StratOpen() && !StickTaken()) { if (driver) InputTap(VK_LCONTROL, 80); else { InputTap(g_cfg.keyCrouch, 80); } crouchArmed = false; XrHaptic(1, 0.2f, 0.03f); } /* (a car: a gear down) */
    if (R.stick.y > -0.3f) crouchArmed = true;

    /* physical crouch: the head physical_crouch_m below where it was at the recenter crouches the Helldiver; up again
     * past 20 cm stands it (the game's crouch is a toggle; sprinting or diving leaves it, so those reset the state) */
    if (g_cfg.physicalCrouch && g_cfg.physicalCrouchM > 0 && !TerminalActive() && !vehicle)
    {
        float drop = g_headCenter.y - hp.y;
        if (!g_physCrouch && drop > g_cfg.physicalCrouchM) { InputTap(g_cfg.keyCrouch, 80); g_physCrouch = true; XrHaptic(0, 0.2f, 0.03f); }
        else if (g_physCrouch && drop < g_cfg.physicalCrouchM - 0.15f) { InputTap(g_cfg.keyCrouch, 80); g_physCrouch = false; }
    }
    if (R.stick.y > 0.75f && fabsf(R.stick.x) < 0.5f && g_pingArmed && !StratOpen() && !StickTaken()) { if (driver) InputTap(VK_LSHIFT, 80); else InputTap(g_cfg.keyPing, 80); g_pingArmed = false; } /* (a gear up) */
    if (R.stick.y < 0.3f) g_pingArmed = true;

    /* X: the grenade. A tap throws it where you look (the game's own throw); held, it goes to the left hand and letting
     * go of X throws it the way the left hand threw */
    /* weapons, grenades and stratagems only in a mission: the ship can spawn the Helldiver with a weapon out (lab), and
     * using it there crashed the game */
    bool armed = state == HF_STATE_MISSION && !driver;
    /* (the key goes down with X: the Helldiver takes half a second to get the grenade out) */
    static bool xKey;
    if (L.button1 && !g_prev.hand[0].button1)
    {
        g_xDownAt = now0;
        g_xHolding = false;
        xKey = !StratOpen() && armed && !g_throw.active;
        if (xKey) InputHold(g_cfg.keyGrenade, true);
    }
    if (L.button1 && xKey && !g_xHolding && now0 - g_xDownAt >= g_cfg.grenadeHoldS) { g_xHolding = true; XrHaptic(0, 0.5f, 0.05f); }
    if (!L.button1 && g_prev.hand[0].button1)
    {
        if (g_xHolding)
        {
            ThrowRelease(PeakVelocity(0), THROW_GRENADE_KEY);
            g_leftThrowUntil = now0 + 1.0;
            g_xHolding = false;
        }
        else if (xKey) InputTap(g_cfg.keyGrenade, (int)fmax(20.0, 90 - (now0 - g_xDownAt) * 1000));
        xKey = false;
    }

    /* the left trigger alone (held): the map in front of you; with the left grip too: stratagems (strat.cpp) */
    bool combo = armed && L.valid && L.trigger > 0.6f && L.squeeze > 0.6f && !g_twoHand && !g_xHolding;
    static double ltSince = -1;
    bool mapWasHeld = g_mapHeld;
    /* With the right hand empty (its grip twice) the left trigger held is the wheel of commands to your squad - follow me, hold, yes, no,
     * thanks - the game's own (its gamepad way: the right shoulder button held, the right stick picks, letting go sends it). The right stick
     * picks, or the left hand moved the way of one. */
    {
        static double since = -1;
        static V3 from;
        bool can = (g_emptyHand || (!g_cfg.triggerMap && !g_twoHand && !SwitchesOn())) && armed && g_canEmote && menuInput == 1 && L.valid && !StratOpen() && !seated && !g_xHolding && L.squeeze < 0.4f;
        if (!can || L.trigger < 0.35f)
        {
            if (g_commandWheel) XrHaptic(0, 0.3f, 0.03f);
            g_commandWheel = false;
            since = -1;
        }
        else if (L.trigger > 0.6f && !g_commandWheel)
        {
            if (since < 0) since = now0;
            if (now0 - since > (g_emptyHand ? 0.15 : 0.25)) /* (with a gun: time for the grip, the stratagems) */
            {
                g_commandWheel = true;
                from = ToV(L.grip.position);
                XrHaptic(0, 0.35f, 0.04f);
                static int logs;
                if (logs++ < 20) LOG("commands: the wheel open (the left trigger held, %s)", g_emptyHand ? "the right hand empty" : "a gun in the right hand");
            }
        }
        if (g_commandWheel)
        {
            V3 d = ToV(L.grip.position) - from, ahead = Norm({headFwdLocal.x, 0, headFwdLocal.z}, {0, 0, -1}), side = {-ahead.z, 0, ahead.x};
            float x = Dot(d, side) / 0.08f, y = d.y / 0.08f;
            bool stick = R.stick.x * R.stick.x + R.stick.y * R.stick.y > 0.09f, hand = x * x + y * y > 0.25f;
            g_commandX = stick ? R.stick.x : hand ? Clampf(x, -1, 1) : 0;
            g_commandY = stick ? R.stick.y : hand ? Clampf(y, -1, 1) : 0;
        }
    }
    if (g_cfg.triggerMap && !g_mapHeld && !StratOpen() && !seated && !g_emptyHand && L.trigger > 0.6f && L.squeeze < 0.3f)
    {
        if (ltSince < 0) ltSince = now0;
        if (now0 - ltSince > 0.3) { g_mapHeld = true; XrHaptic(0, 0.2f, 0.03f); }
    }
    else if (L.trigger < 0.6f) ltSince = -1;
    /* let go of the trigger, or the grip squeezed too (the stratagem menu, the grip a moment late): the map goes */
    if (g_mapHeld && (L.trigger < 0.35f || L.squeeze > 0.6f)) g_mapHeld = false;
    if (g_mapHeld) combo = false;

    /* the right trigger: fire, or throw a held item the old way (a stratagem ball or grenade held in the right hand).
     * A called stratagem's ball, in hand while the menu is still held: the fire key is held for it, so the game's throw
     * has wound up by the let-go and the ball leaves at once, as a grenade held on X does (0.13 tapped fire at the
     * let-go: the wind-up came after it, and the ball left about a second later). */
    bool leftItem = g_xHolding || StratBallInHand() || now0 < g_leftThrowUntil;
    g_leftItem = g_cfg.leftHandThrows && leftItem && (g_selection == 4 || g_selection == 5);
    bool holdingItem = (g_selection == 4 || g_selection == 5) && !leftItem;
    float pull = g_ride.what == RIDE_MECH ? L.trigger : R.trigger; /* (a mech's left gun is on the fire key, its right one on the aim key) */
    static bool tookGun; /* this pull of the trigger brought the gun back: it fires with the next */
    if (g_emptyHand && R.trigger > 0.55f) { EmptyHand(false, "the trigger"); tookGun = true; }
    if (R.trigger < 0.3f) tookGun = false;
    /* (RELOAD by hand: a magazine out of the gun - let go of, ended, or kept too long) */
    if (g_mag.state == MAG_IN_HAND && in.hand[0].squeeze < 0.35f) { g_mag.state = MAG_DROPPED; g_mag.since = now0; LOG("reload by hand: the magazine let go of, not in the gun: the next one at the hip"); }
    if (g_mag.state != MAG_NONE)
    {
        const char* why = !armed ? "ended (not on foot in a mission)" : g_heldEntity != g_mag.entity || g_selection != g_mag.selection ? "ended (another weapon)" :
            g_ride.what || g_emptyHand ? "ended (the gun put away)" : now0 - g_mag.since > 12 ? "ended (12 s without the magazine going in)" : NULL;
        if (why) MagEnd(why);
    }
    bool fire = armed && !tookGun && !MagHoldsFire() && (pull > 0.55f || (g_fireHeld && pull > 0.35f));
    {
        static bool toldHeld;
        if (MagHoldsFire() && pull > 0.55f && !toldHeld) { toldHeld = true; LOG("reload by hand: the trigger pulled while the magazine is out: held back"); }
        if (!MagHoldsFire()) toldHeld = false;
    }
    if (fire && !g_fireHeld) { g_itemThrowHeld = holdingItem; XrHaptic(1, 0.25f, 0.02f); }
    if (!fire && g_fireHeld && g_itemThrowHeld) ThrowRelease(PeakVelocity(1), THROW_FIRE_HELD); /* the fire key stays down until it throws */
    g_fireHeld = fire;
    bool cocked = armed && StratCocked();
    static bool wasCocked;
    if (cocked && !wasCocked) LOG("stratagem: the ball is in hand; the fire key held for its throw");
    wasCocked = cocked;
    InputHold(g_cfg.keyFire, fire || cocked || (g_throw.active && g_throw.how != THROW_GRENADE_KEY));

    /* grab zones: weapons from the shoulders and the hip, a stim at the neck */
    V3 flatLocal = Norm({headFwdLocal.x, 0, headFwdLocal.z}, {0, 0, -1});
    for (int h = 0; h < 2; h++)
    {
        HandState& hs = in.hand[h];
        if (!hs.valid) { g_zoneOf[h] = -1; continue; }
        int zone = ZoneAt(ToV(hs.grip.position), hp, flatLocal);
        if (zone != g_zoneOf[h] && zone >= 0) XrHaptic(h, 0.15f, 0.02f);
        g_zoneOf[h] = zone;
        bool grab = Rising(hs.squeeze, g_prev.hand[h].squeeze, 0.6f) && !(h == 0 && (combo || StratOpen())) && !driver;
        if (grab && zone == Z_PRIMARY && h == 1) { InputTap(g_cfg.keyPrimary, 80); XrHaptic(h, 0.6f, 0.06f); }
        else if (grab && zone == Z_SECONDARY && h == 1) { InputTap(g_cfg.keySecondary, 80); XrHaptic(h, 0.6f, 0.06f); }
        else if (grab && zone == Z_SUPPORT) { InputTap(g_cfg.keySupport, 80); XrHaptic(h, 0.6f, 0.06f); }
        else if (grab && zone == Z_STIM) { InputTap(g_cfg.keyStim, 80); g_stimAt = h == 0 ? now0 : -10; StimUsed(); XrHaptic(h, 0.7f, 0.12f); }
        else if (grab && zone == Z_MAGAZINE && h == 0 && armed) MagTake(now0, WeaponsHeld().melee);
        if (grab && h == 1)
        {
            static double gripAt = -10;
            if (zone >= 0) EmptyHand(false, "a weapon taken");
            else if (now0 - gripAt > 0.4) gripAt = now0;
            else if (g_emptyHand || (g_selection >= 1 && g_selection <= 3 && armed && !g_ride.what)) { EmptyHand(!g_emptyHand, "the grip twice"); gripAt = -10; }
        }
    }
    if (!haveAvatar || g_ride.what || state != HF_STATE_MISSION || hellpod) EmptyHand(false, "not on foot");

    /* the weapon's ray: the right controller's, turned with two hands on it */
    V3 rGrip = ToV(R.grip.position), lGrip = ToV(L.grip.position);
    const bool melee = WeaponsHeld().melee;
    bool reloaded = false, mayReach;
    {
        Q frame = HeldFrame(R);
        V3 aimFwd = QRot(frame, {0, 0, -1}), aimUp = QRot(frame, {0, 1, 0}), aimRight = Norm(Cross(aimFwd, aimUp));
        LearnSupport();
        bool leftGrab = Rising(L.squeeze, g_prev.hand[0].squeeze, 0.6f) && g_zoneOf[0] < 0 && R.valid && L.valid &&
            L.trigger < 0.5f && !leftItem && !StratOpen() && !driver;
        /* where this gun's own left-hand place is (the gun's own joint): a grab there is two hands - even
         * close to the grip, as on a pistol, where it comes before the reload's place under it */
        V3 support;
        bool known = SupportPoint(rGrip, aimRight, aimFwd, aimUp, &support);
        bool atSupport = known && Len(lGrip - support) < (melee ? 0.2f : Len(support - rGrip) > 0.12f ? 0.15f : 0.08f);
        bool atFront = !melee && Len(lGrip - (rGrip + aimFwd * 0.28f)) < 0.2f; /* (a blade has no front to hold: only its own place, if any) */
        /* a long melee weapon: the left hand anywhere on its shaft, as on a staff - it runs through both hands (0.43) */
        float along = Dot(lGrip - rGrip, aimUp);
        bool onShaft = melee && along > 0.12f && along < 0.8f && Len(lGrip - rGrip - aimUp * along) < 0.14f;
        bool canTwo = g_cfg.twoHanded && leftGrab && !g_twoHand && !g_emptyHand, twoNow = canTwo && (atSupport || onShaft || (!known && atFront));
        /* the left hand slapped under the weapon (the magazine): reload */
        if (leftGrab && !twoNow && !melee && Len(lGrip - (rGrip - aimUp * 0.12f + aimFwd * 0.06f)) < 0.11f)
        { InputTap(g_cfg.keyReload, 80); XrHaptic(0, 0.5f, 0.05f); XrHaptic(1, 0.3f, 0.05f); leftGrab = false; reloaded = true; }
        /* the left hand on the weapon's front (or its own place): two hands */
        if (leftGrab && (twoNow || (canTwo && atFront)))
        {
            V3 d = lGrip - rGrip, hand = {Dot(d, aimRight), Dot(d, aimFwd), Dot(d, aimUp)};
            g_twoHand = true;
            V3 place = known ? g_supportNow->pos : V3{0, 0, 0};
            if (Lefty()) place.x = -place.x;
            g_twoAt = onShaft && !atSupport ? V3{0, 0, along} : LeftHandAt(known, place, hand);
            XrHaptic(0, 0.4f, 0.04f);
            XrHaptic(1, 0.2f, 0.03f);
        }
    }
    if (g_twoHand && (L.squeeze < 0.35f || !L.valid || !R.valid)) g_twoHand = false;
    mayReach = g_cfg.reachUse && armed && !g_twoHand && !vehicle && !driver && !g_emoteWheel;
    if (mayReach && Rising(L.squeeze, g_prev.hand[0].squeeze, 0.6f) && g_zoneOf[0] < 0 && L.valid && L.trigger < 0.4f && !leftItem && !StratOpen() && !reloaded)
    {
        V3 d = lGrip - hp;
        if (sqrtf(d.x * d.x + d.z * d.z) > 0.42f || d.y < -0.80f) g_handOut = true;
    }
    WeaponAxes wa = Weapon(in);
    V3 aimDir = WorldDir(wa.fwd);
    {
        SwitchesIn si;
        si.both = g_twoHand && armed && !melee && !g_ride.what && !StratOpen() && !TerminalActive() && g_selection >= 1 && g_selection <= 3;
        si.fires = R.trigger > 0.5f;
        si.trigger = L.trigger;
        si.stick = R.stick;
        si.grip = rGrip; si.fwd = wa.fwd; si.up = wa.up; si.right = wa.right; si.eye = hp;
        si.now = now0;
        SwitchesTick(si);
    }
    /* Shots leave from the weapon as drawn (the hand the arm reached), by its barrel, and meet the line through its sights at
     * the target: the barrel lies 5 to 10 cm under the sights (more on the big guns), so one fired straight along it hits that
     * much under what you aim at. How far that is, the recent shots say, as below; nearer than 15 m it stays 15 (a guess too
     * near would send a long shot high over it). Without the gun's own points: a usual barrel's height. From the controller
     * when the arm is not drawn. */
    static float converge = 20.0f;
    V3 shotFrom = WorldPoint(ToV(R.aim.position) + wa.fwd * 0.08f), shotDir = aimDir, drawnGrip;
    bool apart = behind || g_ride.what == RIDE_GUN || g_ride.what == RIDE_MECH; /* the gun is not in the hand: it aims where the controller points, and shoots itself */
    const bool strikes = melee && !apart; /* a melee weapon in the hand */
    if (apart) { if (!behind) shotFrom = g_eye; }
    else if (inBody && g_avatar.skeleton && g_cfg.armIk && BodyAttachWorld(1, &drawnGrip, NULL) && Len(drawnGrip - WorldPoint(ToV(R.grip.position))) < 0.6f)
    {
        V3 up = WorldDir(wa.up), right = WorldDir(wa.right);
        shotFrom = drawnGrip + aimDir * 0.12f + up * 0.09f;
        GunPoints gun;
        if (armed && WeaponsGunPoints(&gun))
        {
            V3 m = gun.muzzle - drawnGrip, s = gun.sight - drawnGrip;
            float ahead = Dot(m, aimDir), over = Dot(m, up), aside = Dot(m, right), sightUp = Dot(s, up), sightAside = Dot(s, right);
            bool sane = ahead > 0.02f && ahead < 2.5f && fabsf(over) < 0.5f && fabsf(aside) < 0.35f;
            bool sights = sane && gun.haveSight && sightUp > over - 0.02f && sightUp < over + 0.4f && fabsf(sightAside) < 0.35f;
            /* on the barrel's line, but no further out than the receiver: a long barrel held into a bug must still hit it */
            if (sane) shotFrom = drawnGrip + up * over + right * aside + aimDir * fminf(ahead, 0.35f);
            if (sights) shotDir = Norm(drawnGrip + up * sightUp + right * sightAside + aimDir * Clampf(converge, 15, 80) - shotFrom, aimDir);
            static uint64_t told[48];
            static int tellN;
            static uint32_t heldFor, frames;
            if (heldFor != g_heldEntity) { heldFor = g_heldEntity; frames = 0; }
            bool known = false;
            for (int i = 0; i < tellN; i++) known |= told[i] == g_heldResource;
            if (!known && tellN < 48 && ++frames == 45) /* (drawn and settled) */
            {
                told[tellN++] = g_heldResource;
                LOG("gun: %s (%016llx): %s %.0f cm ahead of the hand, %.1f over it, %.1f aside%s; its sight %s%.1f cm over the hand; its root %.1f cm from the hand, its barrel %.1f deg off the controller's",
                    WeaponsHeld().name, (unsigned long long)g_heldResource, gun.name, (double)(ahead * 100), (double)(over * 100), (double)(aside * 100), sane ? "" : " (not used)",
                    gun.haveSight ? "" : "not found: ", gun.haveSight ? (double)(sightUp * 100) : 0.0, (double)(Len(gun.root - drawnGrip) * 100),
                    (double)(acosf(Clampf(Dot(gun.fwd, aimDir), -1, 1)) / kDeg));
            }
        }
    }
    if (R.valid && !apart && !driver && !g_emptyHand && !strikes) WeaponsSetAim(true, shotFrom, shotDir, gameForward, gamePos, g_twoHand);
    else WeaponsSetAim(false, {0, 0, 0}, {1, 0, 0}, gameForward, gamePos, apart);
    /* (from behind a mech, or at a car's gun, the line says where the guns go: nothing else there does) */
    /* (aim_with_view: the game's green laser would run along your view, its camera's: the mod's own runs along the barrel) */
    XrSetLaser((behind ? apart && armed && (g_ride.what != RIDE_CAR || g_selection) : (g_cfg.laser == LASER_RED || (g_cfg.laser == LASER_GAME && g_cfg.aimWithView)) && !apart) &&
        R.valid && !driver && !holdingItem && !leftItem && !g_emptyHand && !strikes,
        LocalPoint(shotFrom), LocalDir(shotDir));

    /* Energy weapons - a beam, a flame - fire no shots to kick the hand with. While one fires (its heat climbs, its rounds go,
     * and no shot has kicked lately) the hand pulses, harder as the gun heats up; both hands with both on the gun. */
    {
        static double readAt, movedAt, nextPulse;
        static float heatWas = -1, heat;
        static int roundsWas = -1;
        bool gun = fire && !apart && !g_emptyHand && g_selection >= 1 && g_selection <= 3;
        if (!gun) { heatWas = -1; roundsWas = -1; }
        else if (now0 - readAt > 0.05)
        {
            readAt = now0;
            Ammo am;
            if (WeaponsHeldAmmo(&am))
            {
                bool heats = am.kind == AMMO_HEAT;
                if (heats ? heatWas >= 0 && am.heat > heatWas + 0.0005f : roundsWas >= 0 && am.rounds < roundsWas) movedAt = now0;
                heatWas = am.heat;
                roundsWas = am.rounds;
                heat = heats ? Clampf(am.heat, 0, 1) : 0.4f;
            }
        }
        if (gun && now0 - movedAt < 0.2 && GetTickCount64() - g_lastKickMs > 300 && now0 >= nextPulse)
        {
            float amp = 0.3f + 0.45f * heat;
            XrHaptic(1, amp, 0.04f);
            if (g_twoHand) XrHaptic(0, amp * 0.7f, 0.04f);
            nextPulse = now0 + 0.085;
        }
    }

    /* The game's camera, steered with the mouse: its yaw is the Helldiver's facing and the way the stick walks, its aim
     * is where the game shoots and points a weapon's laser sight. It follows your head - or, while a weapon is out, the
     * gun: it aims at the point along the gun's ray as far out as what you shoot at, so the game's laser, which runs
     * from the muzzle to where the game's camera ray meets the world, lies along the gun. (The game's camera sits behind
     * the Helldiver: aimed parallel to the gun it misses by its offset.) How far: what the game's own recent shots say
     * (weapons.cpp, WeaponsTargetRange - the camera ray's length to where they meet it), less the stretch between the
     * camera and the muzzle; 20 m without recent shots. 0.18 always took 20 m: off by a few degrees up close ("not 1 to
     * 1"). While a throw waits: the hand's throw. */
    static bool gunAim;
    static float gunW;          /* 0 your head .. 1 the gun, eased */
    static double gunWAt;
    static uint32_t gunFrames, aimFrames, loweredFrames;
    {
        float range = WeaponsTargetRange();
        float want = apart ? 60.0f : range > 0 ? Clampf(range - Dot(shotFrom - gamePos, gameForward), 3.0f, 150.0f) : 20.0f;
        converge += (want - converge) * 0.15f; /* eased: a new estimate each shot would make the aim twitch */
        float apart = acosf(Clampf(Dot(aimDir, f), -1, 1)) / kDeg, gunPitch = asinf(Clampf(aimDir.z, -1, 1)) / kDeg;
        bool can = armed && firstPerson && R.valid && !g_emptyHand && g_selection >= 1 && g_selection <= 3 && !leftItem && !holdingItem && !StratOpen() &&
            !TerminalActive() && !drop3d;
        /* Whenever a weapon is out; your head only with the gun pointed nearly straight down or up (slung, lowered to the
         * feet), where its heading means nothing - and the Helldiver faces and walks by it. Eased over 0.15 s either way.
         * 0.18/0.19 let go of the gun past 45 degrees down: shooting at something near your feet, or the gun simply held
         * low, put the aim and the laser on your view in a snap (your 0.19 test: "sometimes with the gun, other with my
         * view"; its log: the gun 10-100% of each minute). */
        /* aim_with_view (0.34): the game places its markers - pings, objectives, names - for its own camera, which followed
         * the gun: looked at elsewhere, they slid off what they mark (the lab: the gun turned 35 degrees, a ping's marker moved
         * 100 px over a still world; the user: "HUD markers keep shifting around, they could be fixed to the object instead").
         * So the camera follows your view while the gun only is held, and the gun once you shoot (the trigger, a second
         * after), hold it with both hands or aim at a mounted gun; the shots leave the barrel whichever (weapons.cpp). */
        static double shotAt = -10;
        if (R.trigger > 0.3f) shotAt = now0;
        bool engaged = !g_cfg.aimWithView || now0 - shotAt < 1.0 || g_twoHand || g_ride.what != RIDE_NONE || behind; /* ("apart" here is an angle) */
        /* (a melee weapon strikes where you look: its ray goes all over the place in a swing) */
        bool wantGun = can && !strikes && gunPitch > -72.0f && gunPitch < 75.0f && !g_useAim && engaged;
        float dt = Clampf((float)(now0 - gunWAt), 0, 0.1f);
        gunWAt = now0;
        gunW = g_useAim ? 0 : Clampf(gunW + (wantGun ? dt : -dt) * 7.0f, 0, 1);
        gunAim = gunW > 0.5f;
        if (can) { aimFrames++; gunFrames += gunAim; loweredFrames += !wantGun; }
        V3 gunTo = Norm(shotFrom + shotDir * converge - gamePos, f);
        V3 to = g_useAim ? useDir : Norm(Lerp(f, gunTo, gunW), gunTo);
        static double nextLab;
        if (LabActive() && now0 >= nextLab && can)
        {
            nextLab = now0 + 0.5;
            LOG("lab: aim: the game's camera %.1f deg yaw, %.1f pitch; wanted %.1f / %.1f (%s, %.1f m out); the gun %.0f deg off your view",
                (double)(gameYaw / kDeg), (double)(gamePitch / kDeg), (double)(atan2f(to.y, to.x) / kDeg), (double)(asinf(Clampf(to.z, -1, 1)) / kDeg),
                gunAim ? "the gun's point" : "your head", (double)converge, (double)apart);
        }
        /* A mouse move shows in the game's camera some frames later, and each move takes up part of the way: the laser sight
         * trailed a gun being swung by about four frames. So it is steered to where the gun will point by then - only while
         * it turns: held still, the hand's own tremble is not to be made bigger. */
        static float lastYaw, lastPitch, vYaw, vPitch;
        float wantYaw = atan2f(to.y, to.x), wantPitch = asinf(Clampf(to.z, -1, 1));
        float stepYaw = WrapRad(wantYaw - lastYaw), stepPitch = wantPitch - lastPitch;
        lastYaw = wantYaw;
        lastPitch = wantPitch;
        bool jump = fabsf(stepYaw) > 20 * kDeg || fabsf(stepPitch) > 20 * kDeg; /* (a snap turn, another weapon) */
        if (jump || dt <= 0.001f) vYaw = vPitch = 0;
        else { vYaw += (stepYaw / dt - vYaw) * 0.5f; vPitch += (stepPitch / dt - vPitch) * 0.5f; }
        float turning = sqrtf(vYaw * vYaw + vPitch * vPitch) / kDeg, gainNow = g_useAim ? fmaxf(g_cfg.mouseGain, 0.9f) : gunAim ? fmaxf(g_cfg.mouseGain, 0.55f) : g_cfg.mouseGain;
        if (gunAim && g_cfg.aimLead > 0)
        {
            float lead = g_cfg.aimLead * Clampf((turning - 8) / 22, 0, 1) * fminf(((float)g_cfg.mouseDelayFrames + 1 / gainNow - 1) * dt, 0.14f);
            wantYaw += Clampf(vYaw * lead, -15 * kDeg, 15 * kDeg);
            wantPitch = Clampf(wantPitch + Clampf(vPitch * lead, -15 * kDeg, 15 * kDeg), -89 * kDeg, 89 * kDeg);
        }
        if (gunAim && turning > 20)
        {
            g_trailSum += acosf(Clampf(Dot(gameForward, gunTo), -1, 1)) / kDeg;
            g_trailSpeed += turning;
            g_trailN++;
        }
        if (g_throw.active) LearnAndSteer(gameYaw, gamePitch, g_throw.yaw, g_throw.pitch, true, fmaxf(g_cfg.mouseGain, 0.9f));
        else LearnAndSteer(gameYaw, gamePitch, wantYaw, wantPitch, !StratOpen() && !drop3d && !TerminalActive() && !g_emoteWheel && !g_commandWheel, gainNow);
    }
    static double nextAimLog;
    if (now0 >= nextAimLog && aimFrames > 200)
    {
        nextAimLog = now0 + 60;
        LOG("aim: with a weapon out the game's aim followed the gun %.0f%% of the time (the gun pointed nearly straight down or up "
            "%.0f%%: your head); its point %.1f m out", 100.0 * gunFrames / aimFrames, 100.0 * loweredFrames / aimFrames, (double)converge);
        AimStats();
        gunFrames = aimFrames = loweredFrames = 0;
    }

    /* melee: a hard strike of either hand (a fist, or the weapon itself) out from the body and forwards - a jab, a
     * forward swing: past melee_swing_speed, moving mostly ahead and away from the head, the hand out in front. 0.13
     * took any fast hand not coming back (2.2 m/s, across too): its test log has 18 melee hits in 7 minutes that nobody
     * asked for (the hands moving to the map, a stim, a throw's follow-through, quick aiming). Not while the left hand
     * is busy (an item, the weapon's front, the map, the stratagems) or for a second after a throw, a stim or a menu. */
    static double nextMelee, quietUntil;
    if (leftItem || StratOpen() || g_xHolding || g_mapHeld || g_throw.active || stimReady || drop3d || driver || TerminalActive()) quietUntil = now0 + 1.0;
    /* (0.42, melee.cpp) Blows by contact: what goes fast enough has the game's own hit box on it for as long, and hits what it meets. Nothing is
     * pressed, so a hand that moves fast for another reason does nothing but meet the air. */
    const bool contact = MeleeReady();
    if (contact)
    {
        static V3 tipWas;
        static uint64_t tipOf;
        static double tipAt;
        static float tipSpeed;
        bool free = armed && !drop3d && !driver && !vehicle && now0 >= quietUntil && !TerminalActive();
        /* the right hand: the blade's outer half, the gun, or the fist */
        V3 tip = rGrip + wa.up * 0.6f;
        float dt = (float)(now0 - tipAt);
        uint64_t holds = strikes ? g_heldResource : 0;
        if (!holds || tipOf != holds || dt > 0.2f || dt <= 0) tipSpeed = 0;
        else tipSpeed += (Len(tip - tipWas) / dt - tipSpeed) * 0.7f;
        tipOf = holds; tipWas = tip; tipAt = now0;
        GunPoints gp;
        bool gunIn = !strikes && !g_emptyHand && g_selection >= 1 && g_selection <= 3 && !apart;
        float club = gunIn ? WeaponsGunPoints(&gp) ? Clampf(Len(gp.muzzle - gp.root), 0.2f, 1.0f) : 0.5f : 0;
        MeleeHand(1, free && R.valid && R.trigger < 0.3f && !apart, strikes ? tipSpeed * 0.7f : Len(R.gripVelocity), holds, club);
        MeleeHand(0, free && L.valid && L.trigger < 0.3f && !g_twoHand && !leftItem && !Lefty(), Len(L.gripVelocity), 0, 0);
    }
    /* With a melee weapon in the hand (0.38) a swing strikes as well, whichever way it goes - down, across - by its head's speed: the
     * weapon's own attack, the fire key (the trigger still is it too, and holds it). Once a swing: its head slows down in between. */
    bool swung = false;
    {
        static V3 headWas, headV;
        static uint64_t headOf;
        static double headAt, since;
        static bool slow;
        V3 head = rGrip + wa.up * 0.5f;
        float dt = (float)(now0 - headAt);
        bool holds = strikes && R.valid && armed && !g_emptyHand;
        if (!holds || headOf != g_heldResource || dt > 0.2f) { headV = {0, 0, 0}; since = now0; slow = false; }
        else if (dt > 0.001f) headV = Lerp(headV, (head - headWas) * (1 / dt), 0.6f);
        if (holds && headOf != g_heldResource)
        {
            static int logs;
            if (logs++ < 12) LOG("melee: %s in the hand: the controller's handle leans %.0f deg up from its ray, the weapon %+.0f deg forward of it", WeaponsHeld().name,
                (double)(HandleLean(ToQ(R.grip.orientation), ToQ(R.aim.orientation)) / kDeg), (double)(WeaponsHeld().tilt + g_cfg.meleeTilt));
        }
        headOf = holds ? g_heldResource : 0;
        headWas = head;
        headAt = now0;
        if (Len(headV) < 0.8f * g_cfg.meleeSpeed) slow = true;
        if (!contact && holds && slow && now0 - since > 0.6 && now0 >= nextMelee && now0 >= quietUntil && R.trigger < 0.3f && Dot(rGrip - hp, flatLocal) > 0.05f &&
            MeleeSwing(headV, R.gripVelocity, flatLocal, g_cfg.meleeSpeed))
        {
            swung = true;
            slow = false;
            static int logs;
            if (logs++ < 30) LOG("melee: %s swung: its head at %.1f m/s, the hand %.1f (%.1f ahead, %.1f up)", WeaponsHeld().name, (double)Len(headV),
                (double)Len(R.gripVelocity), (double)Dot(headV, flatLocal), (double)headV.y);
        }
    }
    if (swung)
    {
        InputTap(g_cfg.keyFire, 90);
        XrHaptic(1, 0.9f, 0.1f);
        nextMelee = now0 + 0.5;
    }
    for (int h = 0; h < 2 && !contact; h++)
    {
        const HandState& hs = in.hand[h];
        if (!hs.valid || hs.trigger > 0.3f || now0 < quietUntil || now0 < nextMelee || (h == 0 && g_twoHand)) continue;
        V3 v = hs.gripVelocity, hand = ToV(hs.grip.position), out = hand - hp;
        float speed = Len(v), ahead = Dot(out, flatLocal);
        if (speed < g_cfg.meleeSpeed || ahead < 0.15f) continue;
        V3 dir = v * (1.0f / speed);
        float forwards = Dot(dir, flatLocal), away = Dot(dir, Norm(out));
        if (forwards < 0.5f || away < 0.35f) continue;
        InputTap(h == 1 && strikes && !g_emptyHand ? g_cfg.keyFire : g_cfg.keyMelee, 80);
        XrHaptic(h, 0.9f, 0.1f);
        nextMelee = now0 + 0.6;
        static int logged;
        if (logged++ < 30) LOG("melee: the %s hand at %.1f m/s (%.0f%% of it forwards, %.0f cm out in front)", h ? "right" : "left", (double)speed,
            (double)(forwards * 100), (double)(ahead * 100));
    }

    /* the body faces where you look: the game turns the Helldiver to its camera while aiming (missions only: a Helldiver
     * the ship spawns with a weapon out - it happens - aiming there crashed the game in the lab) */
    /* (nor at a mounted gun or in a mech: they turn by themselves, and there the aim key is a mech's other arm) */
    /* (the laser comes and goes as the Helldiver aims: switched, the aim rests for a moment) */
    static int laserWas = -1;
    static double aimRests;
    if (laserWas != g_cfg.laser) { if (laserWas >= 0) aimRests = now0 + 0.35; laserWas = g_cfg.laser; }
    bool canAim = now0 >= aimRests && g_cfg.bodyFollowsView && !g_useAim && !g_emptyHand && !apart && !vehicle && now0 - g_ride.boardedAt > 0.6 && state == HF_STATE_MISSION && !hellpod && g_selection >= 1 && g_selection <= 3 && !g_sprint &&
        !leftItem && !StratOpen() && !TerminalActive() && !g_throw.active && now0 >= g_labNoAimUntil;
    InputHold(g_cfg.keyAim, canAim || (seated && (g_ride.what == RIDE_MECH ? R.trigger : L.trigger) > 0.55f && L.squeeze < 0.3f && !driver));

    /* arms: done by the body pass before the scene update (and drawn through the world-from-local hook). When that pass
     * did not run this frame, solved here: the captured rotations then reach the next frame's world step. */
    /* (an emote ends as you walk, fire or close a grip - closed anew: the raised left hand's stays closed as it plays) */
    if (now0 < g_emoteUntil && (mag > 0.3f || R.trigger > 0.3f || Rising(L.squeeze, g_prev.hand[0].squeeze, 0.6f) ||
                                Rising(R.squeeze, g_prev.hand[1].squeeze, 0.6f))) g_emoteUntil = 0;
    if (inBody && !usedPass && !apart && now0 >= g_emoteUntil)
    {
        BodyUpdate();
        SolveArms(in, rootRot);
        if (g_cfg.hideHead) BodyHideHead();
    }

    /* comfort: the view's edges darken while the stick moves you or turns you smoothly */
    float moving = sqrtf(L.stick.x * L.stick.x + L.stick.y * L.stick.y);
    XrSetVignette(g_cfg.vignette && !apart && !vehicle && (moving > 0.4f || (g_cfg.turnMode == 1 && fabsf(R.stick.x) > 0.2f) || g_leanOver > 0.06f));

    /* The arm pad: a screen lying on the back of the Helldiver's left forearm, fixed to the arm like a wrist computer
     * (it turns with the arm). Its right edge runs along the forearm towards the hand, so with the arm held across the
     * chest it reads level. Seen when it faces the eye. In a mission it shows the mission's map, else the radar; the
     * left trigger alone holds the map up in front of you, bigger (where it was when the trigger went down). The
     * stratagem keypad takes the pad's place while the menu is open. */
    bool mission = state == HF_STATE_MISSION && !hellpod;
    PanelInput panel;
    panel.map = mission && g_cfg.padMap;
    panel.radar = mission;
    panel.me = haveRoot ? root : gamePos;
    panel.heading = atan2f(f.y, f.x);
    StratInput strat;
    strat.play = true;
    strat.combo = combo;
    strat.eye = hp;
    strat.leftVelWorld = PeakVelocity(0);
    strat.tipValid = R.valid;
    /* what presses the keys: a pointer's tip 7 cm out along the right controller's ray, where an index finger pointing
     * from it ends - your own hand's place, drawn in true depth (strat.cpp). 0.13 pressed with the drawn finger's tip:
     * mono, so it never sat in depth where the keys are, and with the arm short of the controller it sat elsewhere too
     * ("doesn't always spawn in the right place and direction"). The drawn hand still points. */
    strat.tipFrom = ToV(R.aim.position);
    strat.tip = strat.tipFrom + QRot(ToQ(R.aim.orientation), {0, 0, -1}) * 0.07f;
    strat.stick = g_cfg.stickArrows ? R.stick : XrVector2f{0, 0};
    static XrPosef frontPose;
    if (g_mapHeld && !mapWasHeld)
    {
        V3 fw = Norm({headFwdLocal.x, 0, headFwdLocal.z}, {0, 0, -1});
        frontPose = FacingEye(hp + fw * 0.5f + V3{0, -0.12f, 0}, hp);
    }
    V3 c, right, up, n;
    bool padFrame = WristPad(in, inBody, &c, &right, &up, &n);
    bool facing = false;
    if (g_mapHeld)
    {
        panel.visible = panel.front = true;
        XrSetPanelPose(true, frontPose, g_cfg.frontMapWidth);
    }
    else if (padFrame)
    {
        V3 toEye = hp - c;
        facing = Len(toEye) < 0.8f && Dot(n, Norm(toEye)) > 0.4f;
        panel.visible = facing && !StratOpen() && !TerminalActive(); /* (a terminal: its keys there instead) */
        XrSetPanelPose(true, MakePose(QFromAxes(right, up, n), c), panel.map ? g_cfg.padMapWidth : g_cfg.panelWidth);
    }
    else XrSetPanelPose(false, {}, 0);
    if (padFrame)
    {
        /* the keypad: in the map's place (the map gives way to it), just over it */
        strat.padValid = true;
        strat.c = c + n * 0.02f;
        strat.right = right;
        strat.up = up;
        strat.n = n;
    }
    StratTick(strat);
    int armKey = StratTerminalKeys(strat, TerminalActive() && !StratOpen() && facing && !g_mapHeld);
    if (armKey >= 0) TerminalKey(armKey);
    static bool wasOpen;
    if (StratOpen() && !wasOpen)
    {
        if (g_padMiss >= 0) LOG("stratagem: the keys on the drawn left forearm (the drawn hand %.0f cm short of the controller, moved the rest)", (double)(g_padMiss * 100));
        else LOG("stratagem: the keys on the left controller's frame (no drawn arm)");
    }
    wasOpen = StratOpen();

    /* the pointing hand's fingertip pulled onto the pointer's tip (g_pointFix); from the second frame it points (the
     * first is still the gun's grip) */
    {
        static int frames;
        static double since;
        V3 tipW;
        if (g_wantPoint && inBody && R.valid && !Lefty() && BodyIndexTip(&tipW))
        {
            if (frames++ == 0) since = now0;
            V3 miss = WorldPoint(strat.tip) - tipW;
            if (frames > 2)
            {
                g_pointFix = g_pointFix + miss * 0.5f;
                float l = Len(g_pointFix);
                if (l > 0.25f) g_pointFix = g_pointFix * (0.25f / l);
            }
            static int logs;
            if (since > 0 && now0 - since > 0.5 && logs++ < 20)
            {
                since = 0;
                LOG("pointing: the drawn fingertip %.1f cm from the pointer's tip (the hand moved %.0f cm for it)", (double)(Len(miss) * 100),
                    (double)(Len(g_pointFix) * 100));
            }
        }
        else { frames = 0; g_pointFix = {0, 0, 0}; }
    }
    g_wantPoint = StratOpen() && !StratBallInHand();
    PanelTick(panel);

    /* the HUD: which of its parts show with this picture; the counter at the gun as drawn (else at the controller) */
    HudInput hud;
    hud.gun = mission && R.valid && !driver && !g_emptyHand && g_selection >= 1 && g_selection <= 3 && !holdingItem && !leftItem && !StratOpen() && !TerminalActive();
    hud.stratagems = StratOpen();
    hud.foot = mission;
    hud.fwd = wa.fwd; hud.up = wa.up; hud.right = wa.right; hud.eye = hp;
    V3 gunHand;
    bool drawn = !apart && inBody && g_avatar.skeleton && g_cfg.armIk && BodyAttachWorld(1, &gunHand, NULL) && Len(gunHand - WorldPoint(rGrip)) < 0.6f;
    hud.grip = drawn ? LocalPoint(gunHand) : rGrip;
    g_hudParts = HudTick(hud);

    g_prev = in;
    double now = NowSeconds();
    static double nextStatus;
    if (now >= nextStatus)
    {
        /* the arm pad's top line: the frame rate, and the held weapon's rounds / magazine (x spare magazines) */
        char status[64], ammo[32] = "";
        snprintf(status, sizeof status, "%s%s%s", XrPaceStatus(), XrShowsStereo() ? " 3D" : "", g_twoHand ? " 2H" : "");
        PanelSetStatus(status);
        Ammo a;
        if (mission && WeaponsHeldAmmo(&a))
        {
            if (a.kind == AMMO_HEAT) snprintf(ammo, sizeof ammo, "%d%% X%d", (int)lroundf(a.heat * 100), a.spare);
            else if (a.capacity > 0) snprintf(ammo, sizeof ammo, "%d/%d X%d", a.rounds, a.capacity, a.spare);
            else snprintf(ammo, sizeof ammo, "%d X%d", a.rounds, a.spare);
        }
        PanelSetAmmo(ammo);
        int hp = -1, hpMax = -1;
        float left = -1;
        if (mission && !VitalsHealth(g_avatar.entity, &hp, &hpMax)) hp = hpMax = -1;
        if (mission && !VitalsMissionLeft(&left)) left = -1;
        PanelSetVitals(hp, hpMax, left);
        nextStatus = now + 0.2;
    }
    g_tickMs += (NowSeconds() - tickStart) * 1000.0;
    static uint32_t ticks;
    ticks++;
    if (now >= g_nextStats)
    {
        if (g_nextStats > 0)
        {
            float bodyYaw = atan2f(rootRot.r[1].y, rootRot.r[1].x);
            LOG("tick: %s person, body %s (unit %08x, arms %s), %s, yaw: head %.0f game %.0f body %.0f deg, mouse %.3f deg per count, selection %u, aim %s",
                firstPerson ? "first" : "third", haveBody ? "found" : "not found", g_avatar.unit, g_avatar.skeleton ? "IK" : "none",
                XrShowsStereo() ? "stereo" : "mono", (double)(atan2f(f.y, f.x) / kDeg), (double)(gameYaw / kDeg), (double)(bodyYaw / kDeg),
                (double)g_gainYaw, g_selection, canAim ? "held" : "off");
            LOG("cpu: the mod's own work on the game thread %.2f ms a frame (the body pass %.2f of it, %u runs in 10 s)",
                ticks ? (g_tickMs + g_passMs) / ticks : 0.0, g_passRuns ? g_passMs / g_passRuns : 0.0, g_passRuns);
            if (g_statEyeN)
                LOG("eye: the head bone %.0f cm over the feet on average, the eye's anchor %.0f cm (standing: %.0f)", g_statHeadZ / g_statEyeN * 100,
                    g_statEyeZ / g_statEyeN * 100, (double)(BodyHeadRest().z * 100));
            g_statHeadZ = g_statEyeZ = 0;
            g_statEyeN = 0;
            WeaponsStats();
            if (g_weighMost > 0.5f * kDeg) LOG("weight: %s (ergonomics %.0f, weight %.2f of 1): up to %.1f deg behind the hand", WeaponsHeld().name, (double)WeaponsHeld().ergonomics, (double)g_weighHeft, (double)(g_weighMost / kDeg));
            g_weighMost = 0;
            BodyStats();
            CarryStats();
            MeleeStats();
            PadStats();
            XrFrameStats();
            for (int h = 0; h < 2; h++)
                if (g_surviveCount[h])
                {
                    LOG("body: %s wrist after the scene update: %.1f cm from where the pass put it (near 0: the arm is drawn as set)",
                        h ? "right" : "left", (double)(g_survive[h] / g_surviveCount[h] * 100));
                    g_survive[h] = 0;
                    g_surviveCount[h] = 0;
                }
        }
        g_passRuns = 0;
        g_passMs = g_tickMs = 0;
        ticks = 0;
        g_nextStats = now + 10;
    }
}
