/* VR settings in the game's own menu (the left menu button): a tab of the mod's beside the game's (Game, Social, Options),
 * opened by pointing at it or with a click of the left stick, and a page in the same grey with what the F keys switch and some more. The stick moves
 * and changes, A changes, B goes back; or point with the right hand and pull the trigger.
 *
 * Drawn and worked by the mod: the game's menu has no place for another tab, and HellForge's screens in the game's UI are
 * worked by a mouse, which cannot reach most of a window taller than the monitor. While the page is up the game's menu gets no
 * buttons; the left stick's click is the tab's as long as that menu is open.
 *
 * What is chosen here or with an F key is kept (graphics.cpp, in the game's settings file): for each setting what hd2vr.ini
 * had and what was chosen, so a line changed in hd2vr.ini since wins. */
#include "common.h"
#include "draw.h"

static const float kSizes[] = {0.7f, 0.85f, 1.0f, 1.2f, 1.4f, 1.7f};
static const struct { int mode; float value; } kTurns[] = {{0, 15}, {0, 30}, {0, 45}, {0, 60}, {0, 90}, {1, 70}, {1, 120}, {1, 180}};
static const char* const kOffOn[] = {"off", "on"};
static const char* const kLevels[] = {"low", "medium", "high", "ultra"};
static const char* const kEyes[] = {"off: one picture", "on: each eye its own"};
static const char* const kWalks[] = {"where the gun points", "where you look", "where the left hand points"};
static const char* const kHuds[] = {"on a visor", "on your left forearm", "the game's own"};
static const char* const kSizeNames[] = {"70%", "85%", "100%", "120%", "140%", "170%"};
static const char* const kTurnNames[] = {"snap 15 degrees", "snap 30 degrees", "snap 45 degrees", "snap 60 degrees", "snap 90 degrees", "smooth, slow", "smooth", "smooth, fast"};
static const char* const kPlaces[] = {"in the dark", "in your ship"};
static const char* const kViews[] = {"third person", "first person"};
static const char* const kVehicles[] = {"from behind", "from the seat"};
static const char* const kLasers[] = {"off", "green: the game's", "red: to where it shoots"};
static const char* const kLights[] = {"off", "automatic"};
static const float kWorlds[] = {0.8f, 0.9f, 1.0f, 1.1f, 1.2f, 1.3f};
static const char* const kWorldNames[] = {"80%: you are bigger", "90%", "100%: true size", "110%", "120%", "130%: you are smaller"};
static const float kHeights[] = {-0.15f, -0.10f, -0.05f, 0, 0.05f, 0.10f, 0.15f, 0.20f};
static const char* const kHeightNames[] = {"15 cm shorter", "10 cm shorter", "5 cm shorter", "the Helldiver's", "5 cm taller", "10 cm taller", "15 cm taller", "20 cm taller"};
static const char* const kRecenter[] = {"as you close the menu"};

/* key: its name where it is kept (NULL: not here) */
static const struct Option { const char* name; const char* key; int count; const char* const* values; const char* about; } kOptions[OPT_COUNT] = {
    {"GRAPHICS", NULL, 4, kLevels, "How sharp each eye's picture is. Lower it when the frame rate on your arm pad is under 45. Applied as you close the menu."},
    {"3D", "3d", 2, kEyes, "Off: both eyes see the same picture, at nearly twice the frame rate."},
    {"FRAME LOCK", "lock", 2, kOffOn, "Evenly paced to the headset. Off: as fast as the game goes."},
    {"WALKING", "walk", WALK_COUNT, kWalks, "Which way the left stick takes you."},
    {"HUD", "hud", HUD_COUNT, kHuds, "Where health, stims, grenades, compass and objectives show."},
    {"HUD SIZE", "hudsize", 6, kSizeNames, "The HUD on the visor."},
    {"ROUNDS ON THE GUN", "counter", 2, kOffOn, "The rounds left, or the heat, at the gun's left side."},
    {"TURNING", "turn", 8, kTurnNames, "What the right stick does to the sides."},
    {"DARKER EDGES", "edges", 2, kOffOn, "The view's edges darken while the stick moves you. It helps against feeling ill."},
    {"LASER SIGHT", "sight", 3, kLasers, "The gun's green laser, or a red line to where it shoots. The right stick's click, held, switches it off and on."},
    {"FLASHLIGHT", "torch", 2, kLights, "Automatic: in the dark. The left stick's click, held, switches it off and on."},
    {"WAR TABLE, LOADOUT", "menus", 2, kPlaces, "Where their screen stands. In your ship it needs an RTX card, and costs about as much as 3D."},
    {"CARS AND MECHS", "vehicles", 2, kVehicles, "From behind you see where you go. From the seat the cabin is around you."},
    {"WORLD SIZE", "world", 6, kWorldNames, "How big the world feels: your head's moves and, with 3D on, your eyes' distance scaled to it."},
    {"HEIGHT", "height", 8, kHeightNames, "Your eyes' height over the Helldiver's own, standing. Taller sees over more; your hands come along."},
    {"VIEW", NULL, 2, kViews, "On foot. Third person: the game's own camera."},
    {"RECENTER", NULL, 1, kRecenter, "Press A, close the menu, stand straight and look ahead: it sets your height and your forward."}};

static int g_stereoOn = 1, g_menusOn = 1; /* what on is: hd2vr.ini's way */
static int g_ini[OPT_COUNT];        /* hd2vr.ini's values */
static bool g_recenterAsked;
static bool g_tellMono;             /* 3D is off because it was left off: said on the ship */

static int Nearest(const float* list, int n, float v)
{
    int best = 0;
    for (int i = 1; i < n; i++) if (fabsf(list[i] - v) < fabsf(list[best] - v)) best = i;
    return best;
}
int OptionGet(int o)
{
    const Settings& c = g_cfg;
    switch (o)
    {
    case OPT_GRAPHICS: return c.graphics; /* (negative: custom, or not chosen yet) */
    case OPT_3D: return c.stereo != 0;
    case OPT_LOCK: return c.frameLock != 0;
    case OPT_WALK: return c.walkDirection;
    case OPT_HUD: return c.hud;
    case OPT_HUDSIZE: return Nearest(kSizes, 6, c.hudSize);
    case OPT_COUNTER: return c.gunCounter != 0;
    case OPT_TURN:
    {
        int best = -1;
        float v = c.turnMode ? c.smoothDegPerSec : c.snapDeg;
        for (int i = 0; i < 8; i++)
            if (kTurns[i].mode == (c.turnMode != 0) && (best < 0 || fabsf(kTurns[i].value - v) < fabsf(kTurns[best].value - v))) best = i;
        return best;
    }
    case OPT_EDGES: return c.vignette != 0;
    case OPT_LASER: return c.laser;
    case OPT_FLASHLIGHT: return c.flashlight != 0;
    case OPT_MENUS: return c.menuVr != 0;
    case OPT_VEHICLES: return c.vehicleSeat != 0;
    case OPT_WORLD: return Nearest(kWorlds, 6, c.worldScale);
    case OPT_HEIGHT: return Nearest(kHeights, 8, c.eyeLift);
    case OPT_VIEW: return c.firstPerson != 0;
    default: return 0;
    }
}
static void Set(int o, int v)
{
    Settings& c = g_cfg;
    switch (o)
    {
    case OPT_GRAPHICS: GraphicsSet(v); break;
    case OPT_3D: c.stereo = v ? g_stereoOn : 0; break;
    case OPT_LOCK: c.frameLock = v; break;
    case OPT_WALK: c.walkDirection = v; break;
    case OPT_HUD: c.hud = v; break;
    case OPT_HUDSIZE: c.hudSize = kSizes[v]; break;
    case OPT_COUNTER: c.gunCounter = v; break;
    case OPT_TURN: c.turnMode = kTurns[v].mode; (kTurns[v].mode ? c.smoothDegPerSec : c.snapDeg) = kTurns[v].value; break;
    case OPT_EDGES: c.vignette = v; break;
    case OPT_LASER: c.laser = v; break;
    case OPT_FLASHLIGHT: c.flashlight = v; break;
    case OPT_MENUS: c.menuVr = v ? g_menusOn : 0; break;
    case OPT_VEHICLES: c.vehicleSeat = v; break;
    case OPT_WORLD: c.worldScale = kWorlds[v]; break;
    case OPT_HEIGHT: c.eyeLift = kHeights[v]; break;
    case OPT_VIEW: GameSetPerson(v != 0); break;
    case OPT_RECENTER: g_recenterAsked = true; break;
    default: break;
    }
}
/* 3D, and the menus' screen in the ship, are DLSS's */
static bool Can(int o) { return (o != OPT_3D && o != OPT_MENUS) || GraphicsRtx() || !XrDevice(); }
static void ValueText(int o, char* out, size_t n)
{
    int v = OptionGet(o), w, h;
    if (!Can(o)) snprintf(out, n, "needs an NVIDIA RTX card");
    else if (o == OPT_GRAPHICS && v < 0) snprintf(out, n, "custom (hd2vr.ini)");
    else if (o == OPT_GRAPHICS && GraphicsSize(v, &w, &h)) snprintf(out, n, "%s: %d x %d an eye", kLevels[v], w, h);
    else if (o == OPT_3D && g_cfg.stereo == 2) snprintf(out, n, "on: from the depth");
    else if (o == OPT_RECENTER && g_recenterAsked) snprintf(out, n, "will do, look ahead");
    else snprintf(out, n, "%s", kOptions[o].values[v]);
}
static void Change(int o, int step)
{
    if (!Can(o)) return;
    int v = OptionGet(o), n = kOptions[o].count;
    Set(o, v < 0 ? 1 : (v + step + n) % n);
    if (kOptions[o].key) GraphicsKeep();
}

/* an F key, a stick's click held: said in the headset */
static void Say(int o, const char* key)
{
    char title[40], text[40];
    snprintf(title, sizeof title, "%s%s%s", key ? key : "", key ? ": " : "", kOptions[o].name);
    ValueText(o, text, sizeof text);
    Notice(title, text);
    LOG("options: %s: %s", title, text);
}
void OptionNext(int o, const char* key) { Change(o, 1); Say(o, key); }
void OptionSet(int o, int v) { Set(o, v); if (kOptions[o].key) GraphicsKeep(); Say(o, NULL); }

/* ---- kept for next time ---- */

void OptionsInit()
{
    if (g_cfg.stereo) g_stereoOn = g_cfg.stereo;
    if (g_cfg.menuVr) g_menusOn = g_cfg.menuVr;
    for (int o = 0; o < OPT_COUNT; o++) g_ini[o] = OptionGet(o);
}
/* "3d=1>0;walk=0>2": hd2vr.ini's value, the chosen one; only what differs */
void OptionsKept(char* out, size_t n)
{
    size_t k = 0;
    out[0] = 0;
    for (int o = 0; o < OPT_COUNT; o++)
        if (kOptions[o].key && OptionGet(o) != g_ini[o] && k + 24 < n)
            k += (size_t)snprintf(out + k, n - k, "%s%s=%d>%d", k ? ";" : "", kOptions[o].key, g_ini[o], OptionGet(o));
}
void OptionsLoad(const char* kept)
{
    for (const char* p = kept; p && *p;)
    {
        char key[16] = "";
        int was = -1, now = -1;
        if (sscanf(p, "%15[a-z0-9]=%d>%d", key, &was, &now) == 3)
            for (int o = 0; o < OPT_COUNT; o++)
                if (kOptions[o].key && !strcmp(kOptions[o].key, key) && was == g_ini[o] && now >= 0 && now < kOptions[o].count)
                {
                    Set(o, now);
                    if (o == OPT_3D && !now) g_tellMono = true;
                    LOG("options: %s: %s, as you left it", kOptions[o].name, kOptions[o].values[now]);
                }
        p = strchr(p, ';');
        if (p) p++;
    }
}

/* ---- the tab and the page ---- */

static constexpr int TW = kOverlayPx[OVL_TAB][0], TH = kOverlayPx[OVL_TAB][1], PW = kOverlayPx[OVL_OPTIONS][0], PH = kOverlayPx[OVL_OPTIONS][1];
static uint32_t g_tabPx[TW * TH], g_pagePx[PW * PH];
static const int kTop = 108, kRow = 54, kGap = 4, kSide = 34;
static const uint32_t kYellow = RGBA(255, 228, 0, 255), kWhite = RGBA(238, 240, 240, 255), kSoft = RGBA(168, 172, 174, 255);
static bool g_open;
static int g_row;
static int g_hover = -1;            /* the row pointed at; OPT_COUNT: the tab or the page, no row of it; -1 nothing */

static void Hatch(Canvas& c, int x0, int y0, int x1, int y1, uint32_t v)
{
    for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x++)
            if (((x + y) & 7) < 3) Blend(c, x, y, v, 255);
}
static void Key(Canvas& c, int x, int y, const char* letter, int cap, uint32_t disc, uint32_t ink)
{
    float r = (float)cap * 0.95f;
    Disc(c, (float)x, (float)y, r, disc);
    TextPx(c, x - TextPxWidth(letter, cap) / 2, y - cap / 2, letter, cap, ink);
}
static void DrawTab(bool lit)
{
    Canvas c = {g_tabPx, TW, TH};
    Clear(c, RGBA(18, 20, 21, 215));
    uint32_t line = lit ? kYellow : RGBA(190, 194, 196, 255);
    if (lit) Hatch(c, 6, TH - 34, TW - 6, TH - 6, RGBA(255, 228, 0, 150));
    Fill(c, 0, TH - 5, TW, TH, line);
    Fill(c, 0, 0, 4, TH, line);
    Fill(c, TW - 4, TH / 2, TW, TH, line);
    TextPx(c, 24, 22, "VR SETTINGS", 34, lit ? kYellow : kWhite);
    TextPx(c, 24, 74, "POINT, OR CLICK THE LEFT STICK", 13, lit ? kWhite : kSoft);
}
/* words wrapped into at most two lines */
static void Wrapped(Canvas& c, int x, int y, int width, const char* s, int cap, uint32_t v)
{
    char line[160] = "";
    for (int rows = 0; *s && rows < 2;)
    {
        const char* end = strchr(s, ' ');
        size_t word = end ? (size_t)(end - s) : strlen(s), have = strlen(line);
        char next[160];
        snprintf(next, sizeof next, "%s%s%.*s", line, have ? " " : "", (int)word, s);
        if (have && TextPxWidth(next, cap) > width)
        {
            TextPx(c, x, y, line, cap, v);
            y += cap + cap * 2 / 3;
            line[0] = 0;
            rows++;
            continue;
        }
        snprintf(line, sizeof line, "%s", next);
        s += word;
        while (*s == ' ') s++;
        if (!*s) TextPx(c, x, y, line, cap, v);
    }
}
static void DrawPage()
{
    Canvas c = {g_pagePx, PW, PH};
    Clear(c, RGBA(20, 22, 23, 246));
    Frame(c, 0, 0, PW, PH, 2, RGBA(92, 96, 98, 255));
    Hatch(c, kSide, 24, PW - kSide, 80, RGBA(255, 255, 255, 14));
    Fill(c, kSide, 24, kSide + 6, 80, kYellow);
    TextPx(c, kSide + 24, 38, "VR SETTINGS", 28, kWhite);
    char ver[32];
    snprintf(ver, sizeof ver, "HD2 VR %s", HD2VR_VERSION);
    TextPx(c, PW - kSide - 16 - TextPxWidth(ver, 15), 45, ver, 15, kSoft);
    for (int o = 0; o < OPT_COUNT; o++)
    {
        int y = kTop + o * (kRow + kGap), mid = y + kRow / 2;
        bool on = o == g_row, can = Can(o);
        Fill(c, kSide, y, PW - kSide, y + kRow, on ? RGBA(96, 88, 4, 235) : o == g_hover ? RGBA(58, 60, 58, 255) : RGBA(36, 38, 40, 255));
        if (on) Frame(c, kSide, y, PW - kSide, y + kRow, 3, kYellow);
        TextPx(c, kSide + 20, mid - 9, kOptions[o].name, 18, can ? kWhite : kSoft);
        char t[48];
        ValueText(o, t, sizeof t);
        int right = PW - kSide - 52, w = TextPxWidth(t, 18);
        TextPx(c, right - w, mid - 9, t, 18, on ? kYellow : can ? kWhite : kSoft);
        if (can && kOptions[o].count > 1)
        {
            float ax = (float)(right + 22), ay = (float)mid, bx = (float)(right - w - 22);
            uint32_t v = on ? kYellow : kSoft;
            Triangle(c, ax - 6, ay - 9, ax - 6, ay + 9, ax + 7, ay, v);
            Triangle(c, bx + 6, ay - 9, bx + 6, ay + 9, bx - 7, ay, v);
        }
    }
    int y = kTop + OPT_COUNT * (kRow + kGap) + 14;
    Wrapped(c, kSide + 4, y, PW - 2 * kSide - 8, kOptions[g_row].about, 16, RGBA(206, 210, 212, 255));
    y = PH - 34;
    Key(c, kSide + 16, y, "B", 16, kWhite, RGBA(16, 18, 20, 255));
    TextPx(c, kSide + 42, y - 8, "BACK", 16, kWhite);
    Key(c, PW - kSide - 118, y, "A", 16, kWhite, RGBA(16, 18, 20, 255));
    TextPx(c, PW - kSide - 92, y - 8, "CHANGE", 16, kWhite);
}

/* what the page shows, as a number: drawn again only as that changes */
static uint32_t Shown()
{
    uint32_t h = (uint32_t)(g_row * 64 + g_hover + 1) * 4 + (g_recenterAsked ? 1 : 0) + (g_open ? 2 : 0);
    for (int o = 0; o < OPT_COUNT; o++) h = h * 31 + (uint32_t)(OptionGet(o) + 3);
    return h;
}
static void DotImage()
{
    static uint32_t px[32 * 32];
    Canvas c = {px, 32, 32};
    Clear(c, RGBA(0, 0, 0, 0));
    Disc(c, 15.5f, 15.5f, 14.5f, RGBA(0, 0, 0, 140));
    Disc(c, 15.5f, 15.5f, 11, RGBA(255, 255, 255, 255));
    XrSetOverlayImage(OVL_DOT, px);
}

/* where a ray meets a quad's front (pixels of its picture); false: beside it */
static bool Meets(V3 from, V3 dir, const XrPosef& pose, float w, int pw, int ph, float* px, float* py, V3* at)
{
    Q q = ToQ(pose.orientation);
    V3 right = QRot(q, {1, 0, 0}), up = QRot(q, {0, 1, 0}), n = QRot(q, {0, 0, 1}), c = ToV(pose.position);
    float down = Dot(dir, n), h = w * (float)ph / (float)pw;
    if (down > -0.05f) return false;
    float t = Dot(c - from, n) / down;
    if (t < 0.1f || t > 12) return false;
    *at = from + dir * t;
    V3 d = *at - c;
    *px = (Dot(d, right) / w + 0.5f) * (float)pw;
    *py = (0.5f - Dot(d, up) / h) * (float)ph;
    return *px >= 0 && *py >= 0 && *px < (float)pw && *py < (float)ph;
}

static void Open(bool on, const char* how)
{
    g_open = on;
    g_recenterAsked = g_recenterAsked && !on;
    XrHaptic(1, 0.3f, 0.03f);
    LOG("options: the VR page %s (%s)", on ? "open" : "closed", how);
}

/* The game thread, each frame, before the menu's gamepad is fed: in, its copy of the controllers, loses what is the page's. */
void OptionsFrame(InputState* in, bool menu, const XrPosef& screen, float w, float h, double now)
{
    static bool wasA, wasB, wasX, wasMenu, wasTrigger, swallow, shown, dot;
    static uint32_t drawn;
    static double tellAt = -1;
    static int heldX, heldY;
    static double nextX, nextY;
    HandState& L = in->hand[0];
    HandState& R = in->hand[1];
    bool a = R.button1, b = R.button2, x = L.stickClick, m = L.menu, trigger = R.trigger > 0.55f;
    if (!menu)
    {
        if (g_open) Open(false, "the menu closed");
        if (shown) { XrSetOverlay(OVL_TAB, false, {}, 0); XrSetOverlay(OVL_OPTIONS, false, {}, 0); XrSetOverlay(OVL_DOT, false, {}, 0); shown = false; }
        if (g_recenterAsked) { g_recenterAsked = false; GameRecenter(); }
        if (g_tellMono && GameState() == HF_STATE_SHIP)
        {
            if (tellAt < 0) tellAt = now + 10;
            if (now > tellAt) { g_tellMono = false; if (!g_cfg.stereo) Notice("3D: off, as you left it", "F6, or game menu: VR settings"); }
        }
        wasA = a; wasB = b; wasX = x; wasMenu = m; wasTrigger = trigger;
        swallow = false;
        return;
    }
    /* the tab in the game's own header, between its tabs (which end at 0.40 of the width) and the currencies (from 0.64); the page over the middle of the screen, a little nearer */
    Q q = ToQ(screen.orientation);
    V3 c = ToV(screen.position), right = QRot(q, {1, 0, 0}), up = QRot(q, {0, 1, 0}), n = QRot(q, {0, 0, 1});
    float tabW = w * 0.14f, pageW = fminf(w * 0.64f, h * 0.92f * (float)PW / (float)PH);
    XrPosef tab = screen, page = screen;
    V3 tabAt = c + right * (w * -0.01f) + up * (h * 0.5f - w * 0.0625f) + n * 0.012f, pageAt = c + n * 0.06f;
    tab.position = {tabAt.x, tabAt.y, tabAt.z};
    page.position = {pageAt.x, pageAt.y, pageAt.z};

    /* pointing */
    V3 from = ToV(R.aim.position), dir = QRot(ToQ(R.aim.orientation), {0, 0, -1}), hit{};
    float px = 0, py = 0;
    int hover = -1, step = 1;
    bool points = false;
    if (R.valid && g_open && Meets(from, dir, page, pageW, PW, PH, &px, &py, &hit))
    {
        points = true;
        hover = OPT_COUNT;
        int row = ((int)py - kTop) / (kRow + kGap);
        if (py >= (float)kTop && row < OPT_COUNT && px > (float)kSide && px < (float)(PW - kSide)) { hover = row; step = px < (float)PW * 0.56f ? -1 : 1; }
    }
    else if (R.valid && !g_open && Meets(from, dir, tab, tabW, TW, TH, &px, &py, &hit)) { points = true; hover = OPT_COUNT; }
    /* elsewhere on the flat screen the dot shows where the hand points (the tab is easier found so); the game's menu
     * itself goes by the sticks, A and B, and gets the trigger */
    float sx, sy;
    bool onScreen = !points && R.valid && Meets(from, dir, screen, w, 1000, (int)(1000 * h / fmaxf(w, 0.01f)), &sx, &sy, &hit);
    if (hover >= 0 && hover != g_hover) XrHaptic(1, 0.12f, 0.012f);
    g_hover = hover;
    bool click = points && trigger && !wasTrigger;

    if (!g_open)
    {
        if ((x && !wasX) || click) Open(true, click ? "pointed at" : "the stick");
    }
    else if ((b && !wasB) || (x && !wasX) || (m && !wasMenu)) { Open(false, b ? "B" : x ? "the stick" : "the menu button"); swallow = true; }
    else
    {
        if (click && hover < OPT_COUNT) { g_row = hover; Change(g_row, kOptions[g_row].count > 2 ? step : 1); XrHaptic(1, 0.4f, 0.03f); }
        if (a && !wasA) { Change(g_row, 1); XrHaptic(1, 0.4f, 0.03f); }
        /* the sticks: a push, then again and again while held */
        float sx = fabsf(L.stick.x) > fabsf(R.stick.x) ? L.stick.x : R.stick.x, sy = fabsf(L.stick.y) > fabsf(R.stick.y) ? L.stick.y : R.stick.y;
        int dx = fabsf(sx) > 0.6f && fabsf(sx) > fabsf(sy) ? (sx > 0 ? 1 : -1) : 0, dy = fabsf(sy) > 0.6f && fabsf(sy) >= fabsf(sx) ? (sy > 0 ? -1 : 1) : 0;
        if (dy && (dy != heldY || now >= nextY)) { nextY = now + (dy == heldY ? 0.13 : 0.42); g_row = (g_row + dy + OPT_COUNT) % OPT_COUNT; XrHaptic(0, 0.15f, 0.012f); }
        if (dx && kOptions[g_row].count > 1 && (dx != heldX || now >= nextX)) { nextX = now + (dx == heldX ? 0.25 : 0.5); Change(g_row, dx); XrHaptic(0, 0.3f, 0.02f); }
        heldX = dx;
        heldY = dy;
    }
    uint32_t look = Shown();
    if (look != drawn || !shown)
    {
        drawn = look;
        DrawPage();
        XrSetOverlayImage(OVL_OPTIONS, g_pagePx);
        DrawTab(g_open || hover >= 0);
        XrSetOverlayImage(OVL_TAB, g_tabPx);
    }
    if (!dot) { dot = true; DotImage(); }
    shown = true;
    XrSetOverlay(OVL_TAB, true, tab, tabW);
    XrSetOverlay(OVL_OPTIONS, g_open, page, pageW);
    XrPosef at = screen;
    hit = hit + n * 0.008f;
    at.position = {hit.x, hit.y, hit.z};
    XrSetOverlay(OVL_DOT, points || onScreen, at, 0.026f);

    wasA = a; wasB = b; wasX = x; wasMenu = m; wasTrigger = trigger;
    /* what the game's menu does not get: everything while the page is up, and until what closed it is let go; the left
     * stick's click always; the trigger that points at the tab */
    if (swallow && !g_open && !a && !b && !x && !m && !trigger) swallow = false;
    if (g_open || swallow)
        for (HandState& s : in->hand) { s.trigger = s.squeeze = 0; s.stick = {0, 0}; s.stickClick = s.button1 = s.button2 = s.menu = false; }
    L.stickClick = false;
    if (points) R.trigger = 0;
}

void OptionsDump(const wchar_t* dir)
{
    wchar_t p[MAX_PATH];
    DrawPage();
    swprintf(p, MAX_PATH, L"%ls/options.bmp", dir);
    SaveBmp(p, g_pagePx, PW, PH);
    DrawTab(false);
    swprintf(p, MAX_PATH, L"%ls/tab.bmp", dir);
    SaveBmp(p, g_tabPx, TW, TH);
}
