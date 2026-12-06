/* Keys pressed with the pointer: a short light stick from the right controller to a tip, in true depth (the game's own
 * picture of the hand is mono: at arm's length it shows each eye the same picture, so the drawn finger never sits where
 * your eyes put the keys). The stratagem keypad on the arm (strat.cpp) uses it.
 *
 * A key presses when the tip comes down through its face (1.2 cm above the panel: the keys' tops) over it - only the
 * key nearest the tip. The same key again needs the tip lifted 1 cm off the faces first (or taken off the panel). 0.11
 * re-armed a key when the tip slid off it, so a tip pushed deep that slid out and back pressed again (the 0.11 log: D
 * three times), and keys whose areas overlapped at the corners could take one push twice. A key hovered stays the one
 * until the tip is clearly over another, so the panel moving a little under the press does not hand it to the
 * neighbour. Another key needs no lift (0.17): the tip, still down, slid off the key it pressed and well into another
 * presses that one - the 0.16 log took 0.7-1.2 s a key, each a lift and a push. */
#include "common.h"
#include "draw.h"

static const float kFaceZ = 0.012f, kReArmZ = 0.022f;

void KeyPressReset(KeyPress& s)
{
    s = KeyPress();
    s.armed = false; /* a tip already on the keys as they come up does not press */
}

int KeyPressTrack(KeyPress& s, const KeyPanel& p, V3 tip, const KeyRect* keys, int n, double now)
{
    V3 rel = tip - p.c;
    float u = Dot(rel, p.right) / p.scale, v = Dot(rel, p.up) / p.scale, z = Dot(rel, p.n);
    s.u = u;
    s.v = v;
    s.z = z;
    /* the key nearest the tip, measured in each key's own size (1 at its edge) */
    auto dist = [&](int k) { return fmaxf(fabsf(u - keys[k].u) / keys[k].hu, fabsf(v - keys[k].v) / keys[k].hv); };
    int nearest = -1;
    float best = 1.35f;
    for (int k = 0; k < n; k++)
    {
        float d = dist(k);
        if (d < best) { best = d; nearest = k; }
    }
    if (s.hover >= 0 && s.hover < n && nearest != s.hover)
    {
        float dh = dist(s.hover);
        if (dh < 1.35f + 0.33f && (nearest < 0 || dh < best + 0.4f)) nearest = s.hover;
    }
    int hover = nearest >= 0 && z < 0.07f && z > -0.06f ? nearest : -1;
    if (hover != s.hover && hover >= 0) XrHaptic(1, 0.12f, 0.015f);
    s.hover = hover;
    if (z > kReArmZ || fabsf(u) > 1.5f * p.halfU || fabsf(v) > 1.5f * p.halfV) { s.armed = true; s.downKey = -1; }
    bool crossed = s.prevZ >= kFaceZ && z < kFaceZ;
    int pressed = -1;
    if (s.armed && nearest >= 0 && crossed && z > -0.06f && now - s.lastPressAt > 0.08)
    {
        s.armed = false;
        s.lastPressAt = now;
        pressed = s.downKey = nearest;
    }
    /* slid, still down, from the key it pressed (well off it) to well inside another */
    else if (!s.armed && s.downKey >= 0 && s.downKey < n && nearest >= 0 && nearest != s.downKey && z < kFaceZ && z > -0.06f &&
             dist(nearest) < 0.9f && dist(s.downKey) > 1.2f && now - s.lastPressAt > 0.12)
    {
        s.lastPressAt = now;
        pressed = s.downKey = nearest;
        s.slides++;
    }
    s.prevZ = z;
    s.aboutToPress = nearest >= 0 && z < kFaceZ + 0.012f && s.armed;
    s.nearKeys = fabsf(u) < 1.8f * p.halfU && fabsf(v) < 1.8f * p.halfV && z < 0.15f && z > -0.06f;
    return pressed;
}


/* the dot at the tip: light while it hovers, yellow when about to press */
static void TipImage(int look)
{
    static int shown = -1;
    if (look == shown) return;
    static uint32_t px[32 * 32];
    Canvas c = {px, 32, 32};
    Clear(c, RGBA(0, 0, 0, 0));
    Disc(c, 15.5f, 15.5f, 14.5f, RGBA(0, 0, 0, 120));
    Disc(c, 15.5f, 15.5f, 11.5f, look ? RGBA(255, 226, 40, 235) : RGBA(215, 240, 255, 200));
    Disc(c, 15.5f, 15.5f, 5.0f, RGBA(255, 255, 255, 255));
    XrSetOverlayImage(OVL_TIP, px);
    shown = look;
}

/* the stick: brightest at the tip end (the image's top row); its width an eighth of its length (the image's shape) */
static void PointerImage()
{
    static bool drawn;
    if (drawn) return;
    const int W = kOverlayPx[OVL_POINTER][0], H = kOverlayPx[OVL_POINTER][1];
    static uint32_t px[16 * 128];
    static_assert(sizeof px / 4 >= (size_t)kOverlayPx[OVL_POINTER][0] * kOverlayPx[OVL_POINTER][1], "pointer image");
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++)
        {
            float across = 1.0f - fabsf((x + 0.5f) / W * 2 - 1), t = (y + 0.5f) / H; /* t 0 at the tip */
            float core = Clampf(across * 1.6f, 0, 1);
            float a = core * core * (0.45f + 0.55f * (1 - t)) * Clampf(t * 40, 0, 1);
            px[y * W + x] = RGBA(225, 245, 255, (int)(235 * a));
        }
    XrSetOverlayImage(OVL_POINTER, px);
    drawn = true;
}

void PointerShow(bool on, V3 from, V3 tip, V3 eye, const KeyPress* s)
{
    float reach = Len(tip - from);
    if (!on || reach < 0.02f)
    {
        XrSetOverlay(OVL_POINTER, false, {}, 0);
        XrSetOverlay(OVL_TIP, false, {}, 0);
        return;
    }
    PointerImage();
    V3 d = (tip - from) * (1.0f / reach), mid = (tip + from) * 0.5f, toEye = eye - mid;
    V3 nrm = Norm(toEye - d * Dot(toEye, d), {0, 0, 1});
    XrSetOverlay(OVL_POINTER, true, Pose(Norm(Cross(d, nrm)), d, nrm, mid), reach / 8);
    if (s && s->nearKeys)
    {
        TipImage(s->aboutToPress ? 1 : 0);
        V3 te = Norm(eye - tip, {0, 0, 1});
        V3 r = Norm(Cross({0, 1, 0}, te), {1, 0, 0});
        V3 u = Norm(Cross(te, r), {0, 1, 0});
        XrSetOverlay(OVL_TIP, true, Pose(r, u, te, tip + te * 0.004f), 0.013f);
    }
    else XrSetOverlay(OVL_TIP, false, {}, 0);
}

/* A key drawn raised on a panel image: its side below its top; pushed (lit), it sinks; hovered, it lights a little. */
void DrawKeyCap(Canvas& c, int cx, int cy, int halfW, int halfH, bool lit, bool hover, uint32_t edge)
{
    int depth = lit ? 3 : hover ? 9 : 14;
    Fill(c, cx - halfW + 4, cy - halfH + depth, cx + halfW + 4, cy + halfH + depth, RGBA(10, 12, 14, 235));
    FillV(c, cx - halfW, cy - halfH + depth - 6, cx + halfW, cy + halfH + depth - 2, RGBA(60, 56, 30, 240), RGBA(28, 26, 16, 240));
    uint32_t top0 = lit ? RGBA(255, 236, 90, 250) : hover ? RGBA(120, 116, 70, 250) : RGBA(70, 74, 80, 245);
    uint32_t top1 = lit ? RGBA(200, 170, 20, 250) : hover ? RGBA(70, 66, 30, 250) : RGBA(34, 36, 40, 245);
    FillV(c, cx - halfW, cy - halfH, cx + halfW, cy + halfH, top0, top1);
    Frame(c, cx - halfW, cy - halfH, cx + halfW, cy + halfH, hover ? 6 : 4, lit || hover ? RGBA(255, 255, 255, 255) : edge);
    Fill(c, cx - halfW + 4, cy - halfH + 4, cx + halfW - 4, cy - halfH + 10, RGBA(255, 255, 255, lit ? 120 : 50)); /* a highlight */
}
