/* Terminals, code pads, dishes, valves.
 *
 * The game keeps a list of its terminals and one of its "minigames" (a code to enter, a dish to turn, a valve) with who is at
 * each. Y at one takes it, as everywhere; from the moment your Helldiver is in one of the lists the controllers work it, and
 * nothing else of play, until it is not any more:
 *   a hand        closed (its grip) and turned, as on a wheel: right round is right, left round left - a valve, a dish
 *   either stick  the arrows, held for as long as the stick is. The game reads nothing else at any of its minigames: the actions
 *                 a stratagem's code is made of, for a dish's left and right too. (Up to 0.29 a dish got the walking keys, which
 *                 are those arrows only with the game's default keys.)
 *   A, Y          use; B back
 * The view eases after the head meanwhile (game.cpp's EyeAnchor): the Helldiver's typing rocks it.
 *
 * Y twice does it by hand, as a gamepad player would, for what is in neither list: the first Y is the game's interact, the second
 * turns the controllers into an Xbox pad, and 0.8 s later the mod presses the pad's A for you. Right stick: the D-pad; left stick: the
 * pad's; A, B: the pad's; Y twice again ends it, as do walking off (the left stick pushed and 1 m covered), a menu, the stratagems.
 *
 * A card floats below your view with the controls while either is on, and shows each arrow as it goes. */
#include "common.h"
#include "draw.h"

static const double kAutoA = 0.8, kAutoAHeld = 0.12; /* the A pressed for you: after Y twice, for how long */
static bool g_active, g_labOn, g_autoA;
static double g_yAt = -10, g_beganAt = -10;
static V3 g_walkFrom;
static bool g_walking;
static WORD g_buttons;      /* the pad buttons it holds this frame */
static int16_t g_lx, g_ly;  /* the pad's left stick */
static int g_lastArrow = -1;
static double g_lastArrowAt = -10;
static XrPosef g_cardPose;
static bool g_cardPlaced;

static int g_at; /* what the Helldiver is at, by the game's own lists */
enum { AT_NOTHING, AT_TERMINAL, AT_MINIGAME };
bool TerminalActive() { return g_at || g_active || g_labOn; }
bool TerminalTaken() { return g_at != AT_NOTHING; }

/* an arrow from the keys on the arm (strat.cpp): held 90 ms, 40 ms after the last one let go (the same arrow twice is two) */
static int g_keyDir = -1;
static double g_keyFrom, g_keyUntil;
void TerminalKey(int dir)
{
    double now = NowSeconds();
    g_keyFrom = now < g_keyUntil + 0.04 ? g_keyUntil + 0.04 : now;
    g_keyUntil = g_keyFrom + 0.09;
    g_keyDir = dir;
    g_lastArrow = dir;
    g_lastArrowAt = now;
    static int logs;
    if (logs++ < 60) LOG("interact: %s (the keys on the arm)", dir == 0 ? "up" : dir == 1 ? "right" : dir == 2 ? "down" : "left");
}

/* the player's own arrow keys (dir 0 up .. 3 left; -1 none) */
static void HoldArrow(int dir)
{
    static const Key Settings::* const kArrows[4] = {&Settings::keyUp, &Settings::keyArrowRight, &Settings::keyDown, &Settings::keyArrowLeft};
    for (int i = 0; i < 4; i++) if (i != dir) InputHold(g_cfg.*kArrows[i], false);
    if (dir >= 0) InputHold(g_cfg.*kArrows[dir], true);
}

static int At(uint32_t me)
{
    static const struct { uint32_t manager, count, list, step, who; int what; } kLists[] =
        {{0x3326DD0, 0x18, 0x50, 0x38, 0, AT_TERMINAL}, {0x3326700, 0x20, 0x58, 0x1470, 0x1458, AT_MINIGAME}};
    static uintptr_t game;
    static bool asked;
    if (!asked)
    {
        asked = true;
        game = strcmp(g_hf->build_id(), "25480438") ? 0 : g_hf->module_base("game.dll", NULL);
        if (!game) LOG("interact: another game build: terminals are worked with Y twice");
    }
    if (!game || !me) return AT_NOTHING;
    for (const auto& l : kLists)
    {
        uintptr_t manager = 0, list = 0;
        uint32_t n = 0, who = 0;
        if (g_hf->read(game + l.manager, &manager, 8) || !manager || g_hf->read(manager + l.count, &n, 4) || n > 256 || g_hf->read(manager + l.list, &list, 8) || !list) continue;
        for (uint32_t i = 0; i < n; i++)
            if (!g_hf->read(list + (uintptr_t)i * l.step + l.who, &who, 4) && who == me) return l.what;
    }
    return AT_NOTHING;
}

static float Flat(V3 d) { return sqrtf(d.x * d.x + d.y * d.y); }

static void Begin(double now)
{
    g_active = true;
    g_autoA = !g_at;
    g_beganAt = now;
    g_walking = false;
    g_cardPlaced = false;
    g_lastArrow = -1;
    LOG("interact: on (Y twice): the controllers are a gamepad");
    XrHaptic(0, 0.5f, 0.1f);
    XrHaptic(1, 0.5f, 0.1f);
}

static void Quiet()
{
    g_buttons = 0;
    g_lx = g_ly = 0;
    g_cardPlaced = false;
    XrSetOverlay(OVL_CARD, false, {}, 0);
}

static void End(const char* why)
{
    g_active = false;
    Quiet();
    LOG("interact: off (%s); the controllers play again", why);
    XrHaptic(0, 0.3f, 0.05f);
}

void TerminalLab(bool on)
{
    g_labOn = on;
    Quiet();
    LOG("lab: interaction mode by hand %s", on ? "on" : "off");
}

void TerminalUpdate(const TerminalSense& s)
{
    int at = s.mission ? At(g_avatar.entity) : AT_NOTHING;
    if (at != g_at)
    {
        if (at && !g_at) { g_cardPlaced = false; g_lastArrow = -1; XrHaptic(0, 0.5f, 0.1f); XrHaptic(1, 0.5f, 0.1f); }
        LOG("interact: %s", at == AT_TERMINAL ? "at a terminal: the sticks are arrows" : at ? "at a dish, a valve, a code: the sticks are arrows" : "left it: the controllers play again");
        g_at = at;
        g_active = false; /* (Y twice by habit: not needed here) */
        if (!at) { HoldArrow(-1); Quiet(); }
    }
    if (g_at) { g_yAt = -10; return; }
    /* Y twice within 0.45 s (a third Y starts the next pair) */
    bool twice = false;
    if (s.interact)
    {
        twice = s.now - g_yAt < 0.45;
        g_yAt = twice ? -10 : s.now;
    }
    if (g_active)
    {
        /* walking off: measured from where the stick was pushed (the game's own step up to a terminal is no walk) */
        if (!s.stickPushed) g_walking = false;
        else if (!g_walking) { g_walking = true; g_walkFrom = s.root; }
        const char* why = NULL;
        if (!s.mission) why = "you are down, a menu or the stratagems opened, or the mission ended";
        else if (twice) why = "Y twice";
        else if (g_walking && Flat(s.root - g_walkFrom) > 1.0f) why = "you walked off";
        if (why) End(why);
        return;
    }
    if (s.mission && twice) Begin(s.now);
}

/* The card: what the controllers do, and the arrow just sent (dir 0 up .. 3 left). */
static uint32_t g_cardPx[kOverlayPx[OVL_CARD][0] * kOverlayPx[OVL_CARD][1]];
static void DrawCard(double now)
{
    Canvas c = {g_cardPx, kOverlayPx[OVL_CARD][0], kOverlayPx[OVL_CARD][1]};
    Clear(c, RGBA(8, 16, 24, 170));
    Frame(c, 0, 0, c.w, c.h, 3, RGBA(120, 200, 235, 220));
    const uint32_t title = RGBA(150, 230, 255, 255), text = RGBA(230, 236, 240, 255), key = RGBA(255, 228, 0, 255);
    Text(c, 14, 12, "INTERACTION MODE", 3, title);
    static const char* const kTaken[5][2] = {{"STICK", "ARROWS"}, {"ARM PAD", "ARROW KEYS"}, {"GRIP", "TURN THE HAND"}, {"Y / A", "USE, LEAVE"}, {"B", "BACK"}};
    static const char* const kByHand[5][2] = {{"R STICK", "ARROWS (D-PAD)"}, {"ARM PAD", "ARROW KEYS"}, {"A / B", "USE / BACK"}, {"L STICK", "WALK OFF"}, {"Y Y", "LEAVE"}};
    const auto& rows = g_at ? kTaken : kByHand;
    for (int i = 0; i < 5; i++)
    {
        Text(c, 14, 54 + 28 * i, rows[i][0], 2, key);
        Text(c, 120, 54 + 28 * i, rows[i][1], 2, text);
    }
    if (g_lastArrow >= 0 && now - g_lastArrowAt < 0.6) Arrow(c, 345, 26, 16, g_lastArrow, key);
}

void TerminalFrame(const InputState& in, double now)
{
    g_buttons = 0;
    g_lx = g_ly = 0;
    if (!TerminalActive()) return;
    const HandState& L = in.hand[0];
    const HandState& R = in.hand[1];
    /* the arrows: once for a flick, held for as long as the stick is */
    static int dir = -1;
    bool left = g_at && L.stick.x * L.stick.x + L.stick.y * L.stick.y > R.stick.x * R.stick.x + R.stick.y * R.stick.y;
    const XrVector2f& stick = left ? L.stick : R.stick;
    float m = sqrtf(stick.x * stick.x + stick.y * stick.y);
    if (m < 0.35f) dir = -1;
    else if (m > 0.7f)
    {
        int d = fabsf(stick.x) > fabsf(stick.y) ? (stick.x > 0 ? 1 : 3) : (stick.y > 0 ? 0 : 2);
        if (d != dir)
        {
            dir = d;
            g_lastArrow = d;
            g_lastArrowAt = now;
            XrHaptic(left ? 0 : 1, 0.25f, 0.02f);
            static int logs;
            if (logs++ < 60) LOG("interact: %s", d == 0 ? "up" : d == 1 ? "right" : d == 2 ? "down" : "left");
        }
    }
    if (g_at)
    {
        /* a hand turning, as on a wheel: the arrow held while it turns (right round: right), a tick in the hand every 20 degrees */
        static bool closed[2];
        static float rollWas[2], ticked[2];
        static double turningUntil;
        static int turnDir = -1;
        for (int h = 0; h < 2; h++)
        {
            const HandState& s = in.hand[h];
            if (!s.valid || s.squeeze < (closed[h] ? 0.35f : 0.6f)) { closed[h] = false; continue; }
            Q q = ToQ(s.grip.orientation);
            V3 f = QRot(q, {0, 0, -1}), up = QRot(q, {0, 1, 0}), ref = Norm(V3{0, 1, 0} - f * f.y, {0, 1, 0});
            float roll = atan2f(Dot(Cross(ref, up), f), Dot(ref, up));
            if (!closed[h]) { closed[h] = true; rollWas[h] = roll; ticked[h] = 0; continue; }
            float d = WrapRad(roll - rollWas[h]);
            rollWas[h] = roll;
            if (fabsf(d) > 0.6f * kDeg) { turnDir = d > 0 ? 1 : 3; turningUntil = now + 0.12; }
            ticked[h] += d;
            if (fabsf(ticked[h]) > 20 * kDeg) { ticked[h] = 0; XrHaptic(h, 0.35f, 0.02f); }
        }
        if (now < turningUntil && dir < 0) dir = turnDir;
        HoldArrow(dir >= 0 ? dir : now >= g_keyFrom && now < g_keyUntil ? g_keyDir : -1);
        InputHold(g_cfg.keyInteract, L.button2 || R.button1);
        if (R.button2) g_buttons |= PAD_B;
    }
    else
    {
        static const WORD kDpad[4] = {PAD_DUP, PAD_DRIGHT, PAD_DDOWN, PAD_DLEFT};
        int hold = dir >= 0 ? dir : now >= g_keyFrom && now < g_keyUntil ? g_keyDir : -1;
        if (hold >= 0) g_buttons |= kDpad[hold];
        /* the A that takes the terminal: yours if you press it first, else the mod's */
        if (R.button1) g_autoA = false;
        if (g_autoA && g_active && now - g_beganAt >= kAutoA)
        {
            if (now - g_beganAt < kAutoA + kAutoAHeld) g_buttons |= PAD_A;
            else g_autoA = false;
        }
        if (R.button1) g_buttons |= PAD_A;
        if (R.button2) g_buttons |= PAD_B;
        g_lx = (int16_t)(Clampf(L.stick.x, -1, 1) * 32767.0f);
        g_ly = (int16_t)(Clampf(L.stick.y, -1, 1) * 32767.0f);
    }

    /* the card: 0.75 m out, 28 degrees below where you looked as it came on, facing you */
    if (!g_cardPlaced && in.valid)
    {
        V3 eye = ToV(in.head.position), fwd = QRot(ToQ(in.head.orientation), {0, 0, -1});
        V3 flat = Norm({fwd.x, 0, fwd.z}, {0, 0, -1});
        V3 c = eye + flat * (0.75f * cosf(28 * kDeg)) + V3{0, -0.75f * sinf(28 * kDeg), 0};
        V3 toEye = Norm(eye - c, {0, 0, 1});
        V3 right = Norm(Cross({0, 1, 0}, toEye), {1, 0, 0});
        g_cardPose = Pose(right, Norm(Cross(toEye, right), {0, 1, 0}), toEye, c);
        g_cardPlaced = true;
    }
    static double nextDraw;
    if (now >= nextDraw)
    {
        DrawCard(now);
        XrSetOverlayImage(OVL_CARD, g_cardPx);
        nextDraw = now + 1.0 / 20;
    }
    if (g_cardPlaced) XrSetOverlay(OVL_CARD, true, g_cardPose, 0.34f);
}

bool TerminalPad(PadState* p)
{
    if (!TerminalActive()) return false;
    p->buttons |= g_buttons;
    p->lx = g_lx;
    p->ly = g_ly;
    return true;
}
