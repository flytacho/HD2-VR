/* Terminals, code pads, dishes, valves.
 *
 * The game keeps a list of its terminals and one of its "minigames" (a code to enter, a dish to turn, a valve) with who is at
 * each. Y at one takes it, as everywhere; from the moment your Helldiver is in one of the lists the controllers work it, and
 * nothing else of play, until it is not any more:
 *   a hand        closed (its grip) and twisted, as on a valve's wheel: right held while it turns clockwise, left the other way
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
 * A card floats above the terminal, over the horizon, with the controls while either is on, and shows each arrow as it goes. */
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
enum { AT_NOTHING, AT_TERMINAL, AT_MINIGAME, AT_VALVE };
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

static bool g_placeKnown;
static V3 g_place;          /* what he is at: its unit's place (world) */
static int At(uint32_t me)
{
    g_placeKnown = false;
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
            if (!g_hf->read(list + (uintptr_t)i * l.step + l.who, &who, 4) && who == me)
            {
                /* (beside each row, its entity's descriptor: the unit at +12) */
                uintptr_t ds = 0, d = 0;
                uint32_t unit = 0;
                float w[16];
                const float* m = !g_hf->read(manager + (l.what == AT_MINIGAME ? 0x48 : 0x40), &ds, 8) && ds && !g_hf->read(ds + 8ull * i, &d, 8) && d && !g_hf->read(d + 12, &unit, 4) && unit &&
                    (!g_eng.alive || (g_eng.alive(unit) & 0xFF)) && g_eng.unitFromHandle(unit) ? g_eng.worldPose(unit, 0) : NULL;
                if (m && !g_hf->read((uintptr_t)m, w, sizeof w)) { g_place = {w[12], w[13], w[14]}; g_placeKnown = true; }
                return l.what;
            }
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
    /* (0.43) A valve is in neither list. What it does is plain: after Y the game takes the gun out of his hands and he holds the wheel,
     * for as long as it turns - a pick-up takes it for a second at most (the user's 0.42 missions: 0.5 to 1.1 s; at the valves 6 and 8 s).
     * So: his hands taken for 1.3 s, starting within a second of Y or a reach, and the stick left alone - a valve. */
    {
        static double usedAt = -10, takenSince = -1;
        static bool valve, spoiled;
        if (s.used) usedAt = s.now;
        if (s.used && spoiled && takenSince >= 0 && s.now - takenSince < 0.4 && !s.stickPushed) spoiled = false; /* (the use a moment after) */
        if (!s.mission || !s.handsTaken)
        {
            static int logs;
            if (takenSince >= 0 && logs++ < 80) LOG("interact: his hands free again after %.1f s%s", s.now - takenSince, s.mission ? "" : " (out of play)");
            takenSince = -1;
            valve = spoiled = false;
        }
        else
        {
            static int logs;
            if (takenSince < 0)
            {
                takenSince = s.now;
                spoiled = s.now - usedAt > 1.0;
                if (logs++ < 80) LOG("interact: his hands taken %.1f s after Y or a reach%s", s.now - usedAt, spoiled ? ": no valve (not just used)" : "");
            }
            if (s.stickPushed && !spoiled) { if (logs++ < 80) LOG("interact: the stick pushed: no valve"); valve = false, spoiled = true; }
            else if (!valve && !spoiled && s.now - takenSince > 1.3) valve = true;
        }
        if (!at && valve) at = AT_VALVE;
    }
    if (at != g_at)
    {
        if (at && !g_at) { g_cardPlaced = false; g_lastArrow = -1; XrHaptic(0, 0.5f, 0.1f); XrHaptic(1, 0.5f, 0.1f); }
        LOG("interact: %s", at == AT_TERMINAL ? "at a terminal: the sticks are arrows" : at == AT_VALVE ? "at a valve (the gun out of his hands after Y): the left grip turns it left, the right grip right" : at ? "at a dish, a valve, a code: the sticks are arrows" : "left it: the controllers play again");
        g_at = at;
        g_active = false; /* (Y twice by habit: not needed here) */
        if (!at)
        {
            HoldArrow(-1);
            if (g_cfg.keyRight.code != g_cfg.keyArrowRight.code) InputHold(g_cfg.keyRight, false);
            if (g_cfg.keyLeft.code != g_cfg.keyArrowLeft.code) InputHold(g_cfg.keyLeft, false);
            Quiet();
        }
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
    static const char* const kTaken[5][2] = {{"STICK", "ARROWS"}, {"ARM PAD", "ARROW KEYS"}, {"GRIP", "TWIST: VALVES"}, {"Y / A", "USE, LEAVE"}, {"B", "BACK"}};
    static const char* const kByHand[5][2] = {{"R STICK", "ARROWS (D-PAD)"}, {"GRIP", "TWIST: VALVES"}, {"A / B", "USE / BACK"}, {"L STICK", "WALK OFF"}, {"Y Y", "LEAVE"}};
    static const char* const kValve[5][2] = {{"L GRIP", "TURN LEFT"}, {"R GRIP", "TURN RIGHT"}, {"Y", "LET GO"}, {"L STICK", "WALK OFF"}, {"", ""}};
    const auto& rows = g_at == AT_VALVE ? kValve : g_at ? kTaken : kByHand;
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
    /* A hand closed and twisted, as on a valve's wheel. The game turns a valve while a movement key is held - right opens it,
     * two turns (wiki: Activate Oil Pumps) - so while a closed hand twists clockwise (as you look along it) faster than 25
     * degrees a second, right is held - the movement key and the arrow - anticlockwise left, and half a second on after it
     * stops: twist, open the hand, turn it back, close it and twist again, and the valve goes on turning. A tick in the hand
     * every 30 degrees. The twist is measured frame to frame about the hand's own pointing, whichever way it points. Up to
     * 0.34 a closed hand had to turn a whole quarter at once for one arrow tap: the user's mission had not one - a wrist
     * twists 60 degrees or so - and the valves were turned with the sticks ("not very intuitive for the players"). */
    /* (0.42) Or the closed hand goes round the wheel, as you would turn a big one: about the valve's own middle where the game says it is, between
     * the two hands with both closed, else a wheel's breadth inward of where the one hand took hold. */
    int twistDir = -1;
    {
        static V3 wheel, was_[2];
        static bool held[2], middle;
        V3 p[2];
        bool shut[2];
        for (int h = 0; h < 2; h++) { p[h] = ToV(in.hand[h].grip.position); shut[h] = in.hand[h].valid && in.hand[h].squeeze > (held[h] ? 0.35f : 0.6f); }
        V3 eye = ToV(in.head.position);
        if (shut[0] != held[0] || shut[1] != held[1])
        {
            V3 at = g_placeKnown ? GameLocal(g_place) : V3{0, 0, 0}, hand = shut[1] ? p[1] : p[0];
            middle = shut[0] || shut[1];
            if (g_placeKnown && Len(V3{at.x - hand.x, 0, at.z - hand.z}) < 0.8f && fabsf(at.y - hand.y) < 0.5f) wheel = at;
            else if (shut[0] && shut[1]) wheel = (p[0] + p[1]) * 0.5f;
            else if (middle)
            {
                V3 ahead = Norm({hand.x - eye.x, 0, hand.z - eye.z}, {0, 0, -1}), side = {-ahead.z, 0, ahead.x};
                wheel = hand + side * (ArmOf(shut[1] ? 1 : 0) == 1 ? -0.17f : 0.17f);
            }
            for (int h = 0; h < 2; h++) { held[h] = shut[h]; was_[h] = p[h]; }
        }
        V3 axis = Norm(wheel - eye, {0, 0, -1});
        static double before;
        float step = (float)Clampf((float)(now - before), 0, 0.1f);
        before = now;
        static bool closed[2];
        static Q was[2];
        static float rate[2], tick[2];
        static double twistUntil = -10, lastNow;
        static int twistWay = -1;
        float dt = (float)Clampf((float)(now - lastNow), 0, 0.1f);
        lastNow = now;
        for (int h = 0; h < 2; h++)
        {
            const HandState& s = in.hand[h];
            if (!s.valid || s.squeeze < (closed[h] ? 0.35f : 0.6f)) { closed[h] = false; rate[h] = 0; continue; }
            Q q = ToQ(s.grip.orientation);
            if (!closed[h]) { closed[h] = true; was[h] = q; rate[h] = tick[h] = 0; continue; }
            Q d = QMul(q, QConj(was[h]));
            if (d.w < 0) d = {-d.x, -d.y, -d.z, -d.w};
            was[h] = q;
            float twist = 2 * atan2f(Dot({d.x, d.y, d.z}, QRot(q, {0, 0, -1})), d.w); /* (+: clockwise as you look along the hand) */
            /* (round the wheel: what the hand went about its middle, as you look at it; the greater of the two counts) */
            V3 r = p[h] - wheel, moved = p[h] - was_[h];
            r = r - axis * Dot(r, axis);
            was_[h] = p[h];
            float round = middle && step > 0 && Len(r) > 0.06f ? Dot(Cross(r, moved), axis) / Dot(r, r) : 0;
            if (fabsf(round) > fabsf(twist)) twist = round;
            if (dt > 0) rate[h] += (twist / dt - rate[h]) * Clampf(dt / 0.12f, 0, 1);
            tick[h] += twist;
            if (fabsf(tick[h]) >= 30 * kDeg) { tick[h] = 0; XrHaptic(h, 0.35f, 0.02f); }
            if (fabsf(rate[h]) > 25 * kDeg)
            {
                int way = rate[h] > 0 ? 1 : 3;
                static int logs;
                if ((way != twistWay || now >= twistUntil) && logs++ < 40)
                    LOG("interact: the %s hand twists %s (%.0f deg/s): %s held", h ? "right" : "left", way == 1 ? "clockwise" : "anticlockwise",
                        (double)(fabsf(rate[h]) / kDeg), way == 1 ? "right" : "left");
                twistWay = way;
                twistUntil = now + 0.5;
                g_lastArrow = way;
                g_lastArrowAt = now;
            }
        }
        if (now < twistUntil) twistDir = twistWay;
    }
    /* at a valve: the left grip left, the right one right (the user: "simple") - a tick in that hand while it turns */
    int gripDir = -1;
    if (g_at == AT_VALVE)
    {
        bool l = L.valid && L.squeeze > 0.6f, r = R.valid && R.squeeze > 0.6f;
        static double tickAt;
        if (l != r)
        {
            gripDir = r ? 1 : 3;
            if (now - tickAt > 0.25) { tickAt = now; XrHaptic(r ? 1 : 0, 0.3f, 0.02f); }
            static int logs, was = -1;
            if (gripDir != was && logs++ < 40) LOG("interact: the valve turns %s (the %s grip)", r ? "right" : "left", r ? "right" : "left");
            was = gripDir;
            g_lastArrow = gripDir;
            g_lastArrowAt = now;
        }
        twistDir = -1;
    }
    int arrow = dir >= 0 ? dir : gripDir >= 0 ? gripDir : twistDir >= 0 ? twistDir : now >= g_keyFrom && now < g_keyUntil ? g_keyDir : -1;
    if (g_at)
    {
        HoldArrow(arrow);
        /* (a valve reads the movement keys: where right and left are other keys than the arrows, those are held too) */
        if (g_cfg.keyRight.code != g_cfg.keyArrowRight.code) InputHold(g_cfg.keyRight, arrow == 1);
        if (g_cfg.keyLeft.code != g_cfg.keyArrowLeft.code) InputHold(g_cfg.keyLeft, arrow == 3);
        InputHold(g_cfg.keyInteract, L.button2 || R.button1);
        if (R.button2) g_buttons |= PAD_B;
    }
    else
    {
        static const WORD kDpad[4] = {PAD_DUP, PAD_DRIGHT, PAD_DDOWN, PAD_DLEFT};
        if (arrow >= 0) g_buttons |= kDpad[arrow];
        /* the A that takes the terminal: yours if you press it first, else the mod's */
        if (R.button1) g_autoA = false;
        if (g_autoA && g_active && now - g_beganAt >= kAutoA)
        {
            if (now - g_beganAt < kAutoA + kAutoAHeld) g_buttons |= PAD_A;
            else g_autoA = false;
        }
        if (R.button1) g_buttons |= PAD_A;
        if (R.button2) g_buttons |= PAD_B;
        g_lx = (int16_t)(Clampf(twistDir == 1 ? 1.0f : twistDir == 3 ? -1.0f : L.stick.x, -1, 1) * 32767.0f); /* (a valve: the pad's stick) */
        g_ly = (int16_t)(Clampf(twistDir >= 0 ? 0.0f : L.stick.y, -1, 1) * 32767.0f);
    }

    /* the card: 0.85 m out, 24 degrees ABOVE the horizon the way you looked as it came on, facing you. A terminal's screen is
     * below the eyes: up to 0.33 the card stood 28 degrees below the gaze, on the screen itself (the user: "the windows with
     * the control instructions are at the same height as the terminal, blocking the view, set them higher or lower"). */
    if (!g_cardPlaced && in.valid)
    {
        V3 eye = ToV(in.head.position), fwd = QRot(ToQ(in.head.orientation), {0, 0, -1});
        V3 flat = Norm({fwd.x, 0, fwd.z}, {0, 0, -1});
        V3 c = eye + flat * (0.85f * cosf(24 * kDeg)) + V3{0, 0.85f * sinf(24 * kDeg), 0};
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
