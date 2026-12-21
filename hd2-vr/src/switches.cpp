/* The held gun's own switches (0.42): what the flat game keeps in the small menu under the held reload key - fire mode, rate of fire, the
 * scope's zoom, the flashlight, the kind of ammunition.
 *
 * Both hands on the gun, the left trigger pulled twice: the right stick works them, up, down, left, right, until the trigger is pulled twice
 * again, the left hand lets go, you fire or leave them alone for a while. The game keeps four for each gun, of twelve kinds (its Weapon
 * instance +0x350: left, right, up, down; 0: none), and has one function that throws a switch of a kind; the mod calls that, so nothing
 * opens over the view and no key is needed. What there is to switch, and how it stands, is written beside the gun. */
#include "common.h"
#include "draw.h"

static bool g_on;
bool SwitchesOn() { return g_on; }

static const char* KindName(uint32_t kind)
{
    static const char* const kNames[13] = {"", "SCOPE ZOOM", "RATE OF FIRE", "FIRE MODE", "AMMUNITION", "FLASHLIGHT", "GUIDANCE", "MODE", "KIND OF ROUND", "MODE", "DETONATOR", "UNDER BARREL", "MODE"};
    return kind < 13 ? kNames[kind] : "";
}
/* the game's list of weapons: the held one's four switches; false: not found */
static bool Read(uint32_t entity, uint32_t kinds[4])
{
    uintptr_t m = (uintptr_t)hf_global_WeaponDatas(g_mod), map = 0, all = 0;
    uint32_t h[3];
    if (!m || !entity || strcmp(g_hf->build_id(), "25480438") || g_hf->read(m + 0x30, &map, 8) || !map || g_hf->read(m + 0x38, h, 12) || !h[0] || h[0] > 1u << 20 || g_hf->read(m + 0x58, &all, 8) || !all) return false;
    for (uint32_t i = 0; i < h[0]; i++)
    {
        uint32_t e[2];
        if (g_hf->read(map + 8ull * ((i + h[2] * entity) & (h[0] - 1)), e, 8)) return false;
        if (e[0] == entity) return !g_hf->read(all + e[1] * 0x3F0ull + 0x350, kinds, 16) && kinds[0] < 13 && kinds[1] < 13 && kinds[2] < 13 && kinds[3] < 13;
        if (e[0] == h[1]) return false;
    }
    return false;
}
static uint32_t ValueOf(int input)
{
    HfFn_WeaponFunctionValue value = hf_fn_WeaponFunctionValue(g_mod);
    void* m = (void*)hf_global_WeaponDatas(g_mod);
    return value && m ? value(m, g_heldEntity, (uint32_t)input) : 0;
}
static void ValueText(uint32_t kind, uint32_t v, char* out, size_t n)
{
    static const char* const kLight[] = {"AUTO", "ON", "OFF"};
    static const char* const kModes[] = {"-", "AUTO", "SINGLE", "BURST", "CHARGE", "SAFE", "UNSAFE", "VOLLEY", "LAUNCHER"};
    if (kind == 5) snprintf(out, n, "%s", v < 3 ? kLight[v] : "");
    else if (kind == 3) { if (v < 9) snprintf(out, n, "%s", kModes[v]); else snprintf(out, n, "%u", v); }
    else snprintf(out, n, "%u", (v & 3) + 1);
}

static uint32_t g_px[kOverlayPx[OVL_SWITCH][0] * kOverlayPx[OVL_SWITCH][1]];
/* a switch's picture as it stands now, 64 px across, its middle at x, y */
static void Icon(Canvas& c, uint32_t kind, uint32_t v, float x, float y, uint32_t ink, uint32_t ground)
{
    auto bullet = [&](float bx, float s) {
        Fill(c, (int)(bx - 5 * s), (int)(y - 8 * s), (int)(bx + 5 * s), (int)(y + 20 * s), ink);
        const float tip[] = {bx - 5 * s, y - 9 * s, bx - 3.5f * s, y - 18 * s, bx, y - 25 * s, bx + 3.5f * s, y - 18 * s, bx + 5 * s, y - 9 * s};
        Poly(c, tip, 5, ink);
        Fill(c, (int)(bx - 6.5f * s), (int)(y + 22 * s), (int)(bx + 6.5f * s), (int)(y + 26 * s), ink);
    };
    if (kind == 1)
    {
        /* a sight: the ring, its cross */
        Disc(c, x, y, 28, ink); Disc(c, x, y, 23, ground);
        Fill(c, (int)x - 1, (int)y - 32, (int)x + 2, (int)y - 8, ink); Fill(c, (int)x - 1, (int)y + 9, (int)x + 2, (int)y + 33, ink);
        Fill(c, (int)x - 32, (int)y - 1, (int)x - 8, (int)y + 2, ink); Fill(c, (int)x + 9, (int)y - 1, (int)x + 33, (int)y + 2, ink);
    }
    else if (kind == 5)
    {
        /* a torch, its light when it is on */
        const float head[] = {x - 4, y - 8, x + 12, y - 17, x + 12, y + 17, x - 4, y + 8};
        Fill(c, (int)x - 30, (int)y - 7, (int)x - 4, (int)y + 8, ink);
        Poly(c, head, 4, ink);
        if (v != 2) for (int i = -1; i < 2; i++)
        {
            const float ray[] = {x + 17, y + i * 8 - 2, x + 33, y + i * 15 - 2, x + 33, y + i * 15 + 2, x + 17, y + i * 8 + 2};
            Poly(c, ray, 4, ink);
        }
    }
    else if (kind == 3 || kind == 2)
    {
        /* rounds: one, three, or a row of them */
        int n = kind == 2 ? (int)(v & 3) + 2 : v == 2 ? 1 : v == 3 || v == 7 ? 3 : v == 1 ? 5 : 1;
        float s = n > 3 ? 0.8f : 1, step = n > 3 ? 13.0f : 17.0f;
        for (int i = 0; i < n; i++) bullet(x + (i - (n - 1) * 0.5f) * step, s);
    }
    else if (kind == 4 || kind == 8 || kind == 11) { bullet(x - 11, 1.15f); Disc(c, x + 14, y + 8, 12, ink); Disc(c, x + 14, y + 8, 7, ground); }
    else { Disc(c, x, y, 24, ink); Disc(c, x, y, 18, ground); Disc(c, x, y, 7, ink); }
}
/* a cross as the right stick has them, the game's way: a picture each, how it stands under it; the one just changed lit */
static void Draw(const uint32_t kinds[4], int lit)
{
    Canvas c = {g_px, kOverlayPx[OVL_SWITCH][0], kOverlayPx[OVL_SWITCH][1]};
    Clear(c, 0);
    const uint32_t white = RGBA(240, 244, 246, 255), yellow = RGBA(255, 228, 0, 255), dark = RGBA(14, 20, 24, 255);
    static const int kX[4] = {-1, 1, 0, 0}, kY[4] = {0, 0, -1, 1}, kDir[4] = {3, 1, 0, 2}; /* left, right, up, down */
    const int mid = c.w / 2, half = 59, out = 130;
    bool any = false;
    for (int i = 0; i < 4; i++)
    {
        Arrow(c, (float)(mid + kX[i] * 40), (float)(mid + kY[i] * 40), 9, kDir[i], kinds[i] ? yellow : RGBA(120, 130, 136, 160));
        if (!kinds[i]) continue;
        any = true;
        bool on = lit == i;
        int x = mid + kX[i] * out, y = mid + kY[i] * out;
        Fill(c, x - half, y - half, x + half, y + half, on ? yellow : dark);
        Frame(c, x - half, y - half, x + half, y + half, 2, on ? white : RGBA(120, 130, 136, 255));
        uint32_t v = ValueOf(i);
        Icon(c, kinds[i], v, (float)x, (float)y - 12, on ? dark : white, on ? yellow : dark);
        char text[16];
        if (kinds[i] == 1) snprintf(text, sizeof text, "ZOOM %u", (v & 3) + 1); else ValueText(kinds[i], v, text, sizeof text);
        TextPx(c, x - TextPxWidth(text, 15) / 2, y + 33, text, 15, on ? dark : yellow);
    }
    if (!any) TextPx(c, mid - TextPxWidth("NOTHING TO SWITCH", 18) / 2, mid + 70, "NOTHING TO SWITCH", 18, white);
}

/* Each frame of play. both: both hands on a gun; stick: the right one's; grip, fwd, up, right: the gun as held (local), eye: the head. */
void SwitchesTick(const SwitchesIn& in)
{
    static bool down, armed;
    static double downAt = -10, tapAt = -10, touchedAt, nextDraw, litAt = -10;
    static int lit = -1;
    static uint32_t gun, kinds[4];
    double now = in.now;
    /* the left trigger twice, each a short pull */
    bool twice = false, was = down;
    down = in.trigger > (down ? 0.35f : 0.6f);
    if (down && !was) { twice = now - tapAt < 0.4; downAt = now; }
    if (!down && was) tapAt = now - downAt < 0.3 && !twice ? now : -10;
    if (!in.both) { tapAt = -10; twice = false; }
    const char* off = !g_on ? NULL : !in.both ? "the left hand off the gun" : in.fires ? "you fire" : gun != g_heldEntity ? "another gun" : twice ? "the trigger twice" : now - touchedAt > 6 ? "left alone" : NULL;
    if (off)
    {
        g_on = false;
        XrSetOverlay(OVL_SWITCH, false, {}, 0);
        XrHaptic(0, 0.3f, 0.03f);
        LOG("switches: over (%s)", off);
        return;
    }
    if (!g_on)
    {
        if (!twice || !Read(g_heldEntity, kinds)) return;
        g_on = true;
        gun = g_heldEntity;
        armed = false;
        lit = -1;
        touchedAt = now;
        nextDraw = 0;
        tapAt = -10;
        XrHaptic(0, 0.5f, 0.05f);
        XrHaptic(1, 0.3f, 0.03f);
        LOG("switches: %s: left %u %s, right %u %s, up %u %s, down %u %s", WeaponsHeld().name, kinds[0], KindName(kinds[0]), kinds[1], KindName(kinds[1]), kinds[2], KindName(kinds[2]), kinds[3], KindName(kinds[3]));
    }
    float x = in.stick.x, y = in.stick.y;
    if (x * x + y * y < 0.09f) armed = true;
    else if (armed && x * x + y * y > 0.4f)
    {
        armed = false;
        touchedAt = now;
        int i = fabsf(x) > fabsf(y) ? (x < 0 ? 0 : 1) : (y > 0 ? 2 : 3);
        HfFn_WeaponFunctionPress press = hf_fn_WeaponFunctionPress(g_mod);
        void* m = (void*)hf_global_WeaponDatas(g_mod);
        /* (read again: an attachment changed meanwhile - a kind the gun has not crashes the game) */
        if (kinds[i] && press && m && Read(g_heldEntity, kinds) && kinds[i])
        {
            uint32_t before = ValueOf(i);
            press((HfWeaponDatas*)m, g_heldEntity, kinds[i]);
            lit = i;
            litAt = now;
            nextDraw = 0;
            XrHaptic(1, 0.6f, 0.04f);
            static int logs;
            if (logs++ < 60) LOG("switches: %s (%u): %u -> %u", KindName(kinds[i]), kinds[i], before, ValueOf(i));
        }
        else XrHaptic(1, 0.15f, 0.02f);
    }
    if (now >= nextDraw)
    {
        nextDraw = now + 0.1;
        if (now - litAt > 1) lit = -1;
        Draw(kinds, lit);
        XrSetOverlayImage(OVL_SWITCH, g_px);
    }
    /* beside the gun on its left, over the hand that holds it, turned to you */
    V3 at = in.grip + in.fwd * 0.16f + in.up * 0.10f - in.right * (Lefty() ? -0.17f : 0.17f), facing = Norm(in.eye - at, -in.fwd), right = Norm(Cross({0, 1, 0}, facing), in.right);
    XrSetOverlay(OVL_SWITCH, true, Pose(right, Cross(facing, right), facing, at), 0.16f);
}

/* lab: every weapon's two switches, how handy it is */
void SwitchesLog()
{
    HfField l = HF_FIELD(WeaponData, weapon_function_left), r = HF_FIELD(WeaponData, weapon_function_right), e = HF_FIELD(WeaponData, ergonomics);
    WeaponsEach([](uint64_t res, const char* name, void* u) {
        const HfField* f = (const HfField*)u;
        HfLiveValue v[3] = {};
        for (int i = 0; i < 3; i++) g_hf->get_live(g_mod, (HfRef)res, &f[i], &v[i]);
        LOG("lab: switches: %s: left %.0f, right %.0f, ergonomics %.0f", name, (double)v[0].now.number, (double)v[1].now.number, (double)v[2].now.number);
    }, (HfField[]){l, r, e});
}
