/* A short notice in the headset: what a key just switched. And one on the monitor, while VR is not on: why. */
#include "common.h"
#include "draw.h"

static uint32_t g_px[kOverlayPx[OVL_NOTICE][0] * kOverlayPx[OVL_NOTICE][1]];
static char g_lines[2][40];
static double g_until = -1;
static bool g_fresh;

void Notice(const char* title, const char* text)
{
    snprintf(g_lines[0], sizeof g_lines[0], "%s", title);
    snprintf(g_lines[1], sizeof g_lines[1], "%s", text);
    for (auto& l : g_lines) for (char* c = l; *c; c++) *c = (char)toupper(*c);
    g_until = NowSeconds() + 3.5;
    g_fresh = true;
}

void NoticeFrame(const InputState& in, double now)
{
    if (g_until < 0) return;
    if (now > g_until) { g_until = -1; XrSetOverlay(OVL_NOTICE, false, {}, 0); return; }
    if (!g_fresh || !in.valid) return;
    g_fresh = false;
    Canvas c = {g_px, kOverlayPx[OVL_NOTICE][0], kOverlayPx[OVL_NOTICE][1]};
    Clear(c, RGBA(8, 16, 24, 190));
    Frame(c, 0, 0, c.w, c.h, 3, RGBA(255, 228, 0, 230));
    Text(c, 16, 14, g_lines[0], 3, RGBA(255, 228, 0, 255));
    Text(c, 16, 54, g_lines[1], 2, RGBA(230, 236, 240, 255));
    XrSetOverlayImage(OVL_NOTICE, g_px);
    /* 1 m out, 14 degrees below where you look, facing you */
    V3 eye = ToV(in.head.position), fwd = QRot(ToQ(in.head.orientation), {0, 0, -1});
    V3 flat = Norm({fwd.x, 0, fwd.z}, {0, 0, -1});
    V3 at = eye + flat * cosf(14 * kDeg) + V3{0, -sinf(14 * kDeg), 0};
    V3 back = Norm(eye - at, {0, 0, 1}), right = Norm(Cross({0, 1, 0}, back), {1, 0, 0});
    XrSetOverlay(OVL_NOTICE, true, Pose(right, Norm(Cross(back, right), {0, 1, 0}), back, at), 0.42f);
}

/* The edge of a menu's flat screen standing in the ship: a shade behind it and the corners in the game's yellow, so it reads as
 * a screen held up there and not as a hole in the room. */
void NoticeFrameAround(const XrPosef& screen, float w, float h, bool on)
{
    static bool drawn;
    if (!on) { XrSetOverlay(OVL_FRAME, false, {}, 0); return; }
    const int W = kOverlayPx[OVL_FRAME][0], H = kOverlayPx[OVL_FRAME][1];
    if (!drawn)
    {
        static uint32_t px[kOverlayPx[OVL_FRAME][0] * kOverlayPx[OVL_FRAME][1]];
        Canvas c = {px, W, H};
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++)
            {
                int in = x < W - 1 - x ? x : W - 1 - x, down = y < H - 1 - y ? y : H - 1 - y;
                if (down < in) in = down;
                px[y * W + x] = RGBA(4, 10, 14, in >= 10 ? 220 : in * 22);
            }
        const uint32_t yellow = RGBA(255, 228, 0, 235);
        const int from = 6, t = 3, len = 34;
        for (int k = 0; k < 4; k++)
        {
            int x = k & 1 ? W - from : from, y = k & 2 ? H - from : from, sx = k & 1 ? -1 : 1, sy = k & 2 ? -1 : 1;
            int x1 = x + sx * len, y1 = y + sy * t, x2 = x + sx * t, y2 = y + sy * len;
            Fill(c, x < x1 ? x : x1, y < y1 ? y : y1, x < x1 ? x1 : x, y < y1 ? y1 : y, yellow);
            Fill(c, x < x2 ? x : x2, y < y2 ? y : y2, x < x2 ? x2 : x, y < y2 ? y2 : y, yellow);
        }
        XrSetOverlayImage(OVL_FRAME, px);
        drawn = true;
    }
    /* a little behind it, a little bigger */
    V3 at = ToV(screen.position) - QRot(ToQ(screen.orientation), {0, 0, 1}) * 0.01f;
    XrPosef pose = screen;
    pose.position = {at.x, at.y, at.z};
    XrSetOverlay(OVL_FRAME, true, pose, fmaxf(w, h * (float)W / (float)H) * 1.08f);
}

/* ---- on the monitor ----
 * HellForge's overlay host draws it, loaded only when there is something to say: with the headset there from the start, never.
 * (A tester of 0.25 had the Sandbox on: the game just ran flat, and only the log said more.) */
static int MonitorDraw(void*, const HfDraw* d, const HfInput* in, float)
{
    const char* what = "";
    int why = XrOff(&what);
    if (in->closing || why == XR_ON) return 0;
    const char *title = "VR COULD NOT START", *a = what, *b = "F11 tries again. The log of this session says more.";
    if (InputSandboxed())
    {
        title = "VR CANNOT REACH YOUR HEADSET: HELLFORGE'S SANDBOX IS ON";
        a = "Windows keeps a sandboxed game away from the headset's software.";
        b = "Close the game, turn Sandbox off in HellForge's Settings, then press PLAY.";
    }
    else if (why == XR_OFF_HEADSET)
    {
        title = "VR IS WAITING FOR YOUR HEADSET";
        a = "Connect it to this PC, with Virtual Desktop, SteamVR or Meta Link, and put it on.";
        b = "VR then starts by itself.";
    }
    else if (why == XR_OFF_RUNTIME)
    {
        title = "VR FOUND NO HEADSET SOFTWARE";
        a = "Start Virtual Desktop Streamer (or SteamVR) and make it the PC's OpenXR runtime in its settings.";
        b = "Then connect the headset and press F11.";
    }
    else if (why == XR_OFF_GPU)
    {
        title = "THE GAME RUNS ON ANOTHER GRAPHICS CARD THAN THE HEADSET";
        a = "Windows Settings, System, Display, Graphics: add helldivers2.exe, High performance.";
        b = "Then start the game again.";
    }
    else if (why == XR_OFF_NOFRAMES)
    {
        title = "VR GETS NO PICTURE: ANOTHER PROGRAM HOLDS THE GAME'S";
        a = what;
        b = "Close it (look in the system tray too) or turn its overlay off, then start the game again.";
    }
    else if (why == XR_OFF_ENDED)
    {
        title = "THE HEADSET'S SOFTWARE ENDED VR";
        a = "Connect the headset again and press F11.";
        b = "";
    }
    /* at the top of what the monitor shows of the window, of a size with that (screen units) */
    float left = 0, top = 0, right = d->width, bottom = d->height;
    RECT client, seen;
    if (WindowVisible(&client, &seen))
    {
        left = (float)(seen.left - client.left) / d->pixels;
        top = (float)(seen.top - client.top) / d->pixels;
        right = (float)(seen.right - client.left) / d->pixels;
        bottom = (float)(seen.bottom - client.top) / d->pixels;
    }
    float k = (bottom - top) / 1080, w = 0;
    for (;;)
    {
        float wt = d->text_width(title, 32 * k, HF_FACE_TITLE), wa = d->text_width(a, 25 * k, HF_FACE_BODY), wb = d->text_width(b, 25 * k, HF_FACE_BODY);
        w = (wt > wa ? wt : wa) > wb ? (wt > wa ? wt : wa) : wb;
        if (w + 100 * k <= right - left || k < 0.2f) break;
        k *= 0.95f;
    }
    float x = (left + right - w) * 0.5f, y = top + 60 * k;
    d->rect(x - 30 * k, y, x + w + 30 * k, y + (*b ? 168 : 130) * k, HF_RGBA(8, 14, 20, 235), HF_RGBA(255, 228, 0, 255), 3 * k);
    d->text(x, y + 38 * k, title, 32 * k, HF_FACE_TITLE, HF_ALIGN_LEFT, HF_RGBA(255, 228, 0, 255));
    d->text(x, y + 86 * k, a, 25 * k, HF_FACE_BODY, HF_ALIGN_LEFT, HF_RGBA(235, 240, 244, 255));
    d->text(x, y + 124 * k, b, 25 * k, HF_FACE_BODY, HF_ALIGN_LEFT, HF_RGBA(235, 240, 244, 255));
    return 1;
}

void MonitorNotice(double now)
{
    static int screen = -1; /* -1 not added, 0 refused */
    static double since = -1;
    static bool shown;
    const char* what;
    int why = XrOff(&what);
    if (why == XR_ON || why == XR_OFF_STARTING || !g_cfg.cameraOverride) since = -1; /* (F10 takes it away too) */
    else if (since < 0) since = now;
    /* (a session made again is there before 2 s; "waiting" is enough said after 90 s, for someone who plays without the headset) */
    bool show = since >= 0 && now - since > 2 && (why != XR_OFF_HEADSET || InputSandboxed() || now - since < 90);
    if (show == shown || !screen) return;
    shown = show;
    if (screen < 0)
    {
        HfScreen s = {};
        s.size = sizeof s;
        s.name = "HD2 VR: why VR is off";
        s.draw = MonitorDraw;
        screen = g_hf->add_screen(g_mod, &s);
        if (!screen) { LOG("monitor: HellForge draws no note there (modloader.log says why)"); return; }
    }
    g_hf->screen_show(g_mod, screen, show);
    LOG("monitor: the note why VR is off %s (%d%s%s)", show ? "shows" : "is gone", why, *what ? ": " : "", what);
}

void NoticeDump(const wchar_t* dir)
{
    wchar_t p[MAX_PATH];
    swprintf(p, MAX_PATH, L"%ls/notice.bmp", dir);
    SaveBmp(p, g_px, kOverlayPx[OVL_NOTICE][0], kOverlayPx[OVL_NOTICE][1]);
}
