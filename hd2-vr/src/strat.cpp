/* Stratagems in VR.
 *
 *   hold the left trigger and grip   the game's stratagem menu (the stratagem key held); four big arrow keys appear on
 *                                    the left forearm, where the map is, and a hologram of your stratagems' codes
 *                                    floats up and beyond them
 *   press the arrow keys             with the pointer's tip (a short stick from the right controller, in true depth,
 *                                    with a dot at its end), down onto a key: one arrow each (the keys that continue a
 *                                    code glow)
 *   a code completes                 the game puts the ball in hand - drawn in the left hand (body.cpp) - and the fire
 *                                    key is held for it (game.cpp), so the game's throw winds up at once
 *   let go of trigger and grip       throws it the way the left hand swung (a gentle let-go: where you look)
 *   let go before a code completes   cancels
 *
 * The codes: each stratagem of the local player's mission loadout (PlayerHistory, else the saved Profile), its input
 * from its StratagemDefinition row (get_live: +0x40 the directions, +0x48 how many; 1 up, 2 right, 3 down, 4 left). */
#include "common.h"
#include "draw.h"
#include "stratnames.h"

/* ---- the loadout's codes ---- */

struct Strat { uint32_t type; int dirs[12]; int len; char name[28]; float cooldown; int uses; };
static Strat g_list[20];
static constexpr int LIST = sizeof g_list / sizeof *g_list;
static int g_listCount;
static double g_nextLoad;

/* Cooldowns and uses (0.18): when each type's beacon last went off this mission and how many times (HF_ON_STRATAGEM),
 * against its definition's cooldown and uses per mission. An estimate for the hologram only - the codes are never held
 * back by it (the game decides). */
struct Called { uint32_t type; double at; int count; };
static Called g_called[16];
static int g_calledCount;
void StratActivated(uint32_t type)
{
    Called* c = NULL;
    for (int i = 0; i < g_calledCount && !c; i++)
        if (g_called[i].type == type) c = &g_called[i];
    if (!c && g_calledCount < 16) { c = &g_called[g_calledCount++]; *c = {type, 0, 0}; }
    if (!c) return;
    c->at = NowSeconds();
    c->count++;
    static int logs;
    if (logs++ < 40) LOG("stratagem: type %u went off (%d this mission)", type, c->count);
}
void StratMissionReset() { g_calledCount = 0; }
static const Called* CalledOf(uint32_t type)
{
    for (int i = 0; i < g_calledCount; i++)
        if (g_called[i].type == type) return &g_called[i];
    return NULL;
}
/* a code's cooldown left (s, 0 none) and uses left (-1: no limit) */
static void Left(const Strat& s, double now, double* left, int* uses)
{
    const Called* called = CalledOf(s.type);
    *left = called && s.cooldown > 0 ? s.cooldown - (now - called->at) : 0;
    *uses = s.uses < 0 ? -1 : s.uses - (called ? called->count : 0);
}

static const char* NameOf(uint32_t type)
{
    for (const auto& n : kStratNames)
        if (n.type == type) return n.name;
    return NULL;
}

/* its name, as the game writes it, in the letters the hologram has */
static void GameName(uint32_t textId, char* out, size_t size)
{
    static HfFn_EngineText text;
    if (!text) text = hf_fn_EngineText(g_mod);
    const char* s = text && textId ? (const char*)text(textId) : NULL;
    size_t n = 0;
    for (; s && *s && n + 1 < size; s++)
        if ((unsigned char)*s < 0x80) out[n++] = (char)toupper(*s);
    out[n] = 0;
}

static bool ReadCode(uint32_t type, Strat* out)
{
    /* one a mod added: its own row */
    uintptr_t row = g_hf->size >= offsetof(HfApi, stratagem_row) + sizeof g_hf->stratagem_row && g_hf->stratagem_row ? g_hf->stratagem_row(type) : 0;
    if (!row && type >= 150) return false;
    if (row)
    {
        HfStratagemSettings r;
        uint32_t d[12] = {};
        if (g_hf->read(row, &r, sizeof r) || !r.code || !r.code_length || r.code_length > 12 || g_hf->read((uintptr_t)r.code, d, 4 * (size_t)r.code_length)) return false;
        for (uint32_t i = 0; i < r.code_length; i++)
        {
            if (d[i] < 1 || d[i] > 4) return false;
            out->dirs[i] = (int)d[i] - 1;
        }
        out->len = (int)r.code_length;
        out->type = type;
        out->cooldown = r.cooldown;
        out->uses = r.uses < 1000 ? (int)r.uses : -1;
        GameName(r.name_text, out->name, sizeof out->name);
        if (!out->name[0]) snprintf(out->name, sizeof out->name, "STRATAGEM");
        return true;
    }
    if (g_hf->size < offsetof(HfApi, get_live) + sizeof g_hf->get_live || !g_hf->get_live) return false;
    uint32_t dirs[12] = {};
    uint32_t len = 0;
    /* HellForge's StratagemCode row: base-5 digits, the first lowest (the definition row's code pointer is not a value
     * get_live reads: lab, session 0.8b) */
    HfField packedField = HF_FIELD(StratagemCode, packed);
    HfLiveValue pv = {};
    int rp = g_hf->get_live(g_mod, (HfRef)type, &packedField, &pv);
    uint32_t packed = rp ? (uint32_t)pv.now.number : 0;
    while (packed && len < 12) { dirs[len++] = packed % 5; packed /= 5; }
    if (!len)
    {
        HfField code = HF_FIELD(StratagemSettings, code), length = HF_FIELD(StratagemSettings, code_length);
        HfLiveValue v = {}, n = {};
        int rc = g_hf->get_live(g_mod, (HfRef)type, &code, &v), rl = g_hf->get_live(g_mod, (HfRef)type, &length, &n);
        len = rl ? (uint32_t)n.now.number : 0;
        if (!rc || !v.now.u64 || len == 0 || len > 12 || g_hf->read((uintptr_t)v.now.u64, dirs, 4 * (size_t)len)) len = 0;
    }
    static int logged;
    if (!len && logged < 4) { logged++; LOG("stratagems: type %u: its code could not be read (StratagemCode %s)", type, rp ? "read, empty" : "not read"); }
    if (!len) return false;
    for (uint32_t i = 0; i < len; i++)
    {
        if (dirs[i] < 1 || dirs[i] > 4) return false;
        out->dirs[i] = (int)dirs[i] - 1; /* 0 up, 1 right, 2 down, 3 left */
    }
    out->len = (int)len;
    out->type = type;
    HfField cooldown = HF_FIELD(StratagemSettings, cooldown), uses = HF_FIELD(StratagemSettings, uses);
    HfLiveValue cv = {}, uv = {};
    out->cooldown = g_hf->get_live(g_mod, (HfRef)type, &cooldown, &cv) ? (float)cv.now.number : 0;
    out->uses = g_hf->get_live(g_mod, (HfRef)type, &uses, &uv) && uv.now.number < 1000 ? (int)uv.now.number : -1; /* 0xFFFFFFFF: unlimited */
    const char* name = NameOf(type);
    if (type == HF_STRATAGEM_REINFORCEMENT_BEACON) name = "REINFORCE";
    else if (type == HF_STRATAGEM_SOSBEACON) name = "SOS BEACON";
    snprintf(out->name, sizeof out->name, "%s", name ? name : "STRATAGEM");
    return true;
}

static bool Listed(uint32_t type)
{
    for (int i = 0; i < g_listCount; i++)
        if (g_list[i].type == type) return true;
    return false;
}

static void Add(uint32_t type)
{
    if (type == 0 || type > 4096 || g_listCount >= LIST || Listed(type)) return;
    if (ReadCode(type, &g_list[g_listCount])) g_listCount++;
}

/* The local player's record in PlayerHistory: alone, the only one. */
static uintptr_t PlayerRecord()
{
    HfPlayerHistory* ph = hf_global_PlayerHistory(g_mod);
    if (!ph) return 0;
    uint32_t count = 0;
    if (g_hf->read((uintptr_t)ph + 0x2D200, &count, 4) || count != 1) return 0;
    return (uintptr_t)ph;
}

static void LoadList(bool log)
{
    g_listCount = 0;
    uintptr_t rec = PlayerRecord();
    int fromHistory = 0;
    if (rec)
    {
        /* the loaded copy (a mission's) first, then the loadout itself */
        static const uintptr_t loadouts[2] = {0xA28, 0x38};
        for (uintptr_t lo : loadouts)
        {
            uint32_t n = 0;
            if (g_hf->read(rec + lo + 0x788, &n, 4) || n == 0 || n > 32) continue;
            for (uint32_t i = 0; i < n; i++)
            {
                uint32_t type = 0;
                if (!g_hf->read(rec + lo + 0x188 + 0x30 * (uintptr_t)i, &type, 4)) Add(type);
            }
            fromHistory = g_listCount;
            if (g_listCount) break;
        }
    }
    if (!g_listCount)
    {
        /* the saved loadout: {stable id, uses} pairs at +0x4C; stable ids to types through HellForge's Lua bridge */
        HfProfile* pr = hf_global_Profile(g_mod);
        typedef uint32_t (*StableToType)(uint32_t);
        static StableToType toType;
        if (!toType)
        {
            HMODULE loader = GetModuleHandleA("hellforge_modloader.dll");
            if (loader) toType = (StableToType)(void*)GetProcAddress(loader, "hellforge_lua_stratagem_type");
        }
        for (int i = 0; pr && toType && i < 32 && g_listCount < 6; i++)
        {
            uint32_t pair[2];
            if (g_hf->read((uintptr_t)pr + 0x4C + 8 * (uintptr_t)i, pair, sizeof pair) || pair[0] == 0) continue;
            Add(toType(pair[0]));
        }
    }
    /* an Eagle brings its rearming along */
    for (int i = 0, n = g_listCount; i < n; i++)
    {
        HfField linked = HF_FIELD(StratagemSettings, linked_type);
        HfLiveValue v = {};
        if (g_list[i].type < 150 && g_hf->get_live(g_mod, (HfRef)g_list[i].type, &linked, &v)) Add((uint32_t)v.now.number);
    }
    /* every mission has these */
    Add(HF_STRATAGEM_REINFORCEMENT_BEACON);
    Add(HF_STRATAGEM_RESUPPLY);
    if (log)
    {
        char line[512];
        int used = 0;
        for (int i = 0; i < g_listCount && used < 440; i++)
        {
            used += snprintf(line + used, sizeof line - used, " %s(", g_list[i].name);
            for (int k = 0; k < g_list[i].len; k++) used += snprintf(line + used, sizeof line - used, "%c", "URDL"[g_list[i].dirs[k]]);
            used += snprintf(line + used, sizeof line - used, ")");
        }
        LOG("stratagems: %d known (%d from the mission loadout):%s", g_listCount, fromHistory, g_listCount ? line : " none");
    }
}

void StratLogLoadout() { LoadList(true); }

/* Arrows that start no code of the list: one a mission or another mod hands out? Completed, it joins the list. (Only
 * those: among all 149 of the game's, nearly any slip of the finger starts some code.) */
static bool Elsewhere(const int* input, int count)
{
    static Strat all[400];
    static int n = -1;
    if (n < 0)
    {
        n = 0;
        for (uint32_t type = 1, gone = 0; type < 1200 && n < 400 && gone < 40; type++)
        {
            HfField hud = HF_FIELD(StratagemSettings, hud_type);
            HfLiveValue v = {};
            bool mission = type >= 150 || (g_hf->get_live(g_mod, (HfRef)type, &hud, &v) && v.now.number == 1);
            bool ok = mission && ReadCode(type, &all[n]);
            if (ok) n++;
            gone = ok || type < 150 ? 0 : gone + 1;
        }
        LOG("stratagems: %d more codes of missions and mods", n);
    }
    bool possible = false;
    for (int i = 0; i < n; i++)
    {
        if (count > all[i].len || memcmp(all[i].dirs, input, sizeof *input * (size_t)count)) continue;
        possible = true;
        if (count != all[i].len) continue;
        if (g_listCount >= LIST) g_listCount = LIST - 1;
        Add(all[i].type);
        LOG("stratagem: %s is not in the loadout, but its code is this", all[i].name);
        break;
    }
    return possible;
}

/* ---- the keypad and the hologram ---- */

enum { K_UP, K_RIGHT, K_DOWN, K_LEFT };
static constexpr int KP = kOverlayPx[OVL_KEYPAD][0];   /* square */
static constexpr int HW = kOverlayPx[OVL_HOLOGRAM][0], HH = kOverlayPx[OVL_HOLOGRAM][1];
static uint32_t g_keypadPx[KP * KP], g_holoPx[HW * HH];

static bool g_open, g_ready;
static double g_openedAt, g_releasedAt = -10, g_readyAt;
static int g_input[12], g_inputCount;
static int g_queue[12], g_queueCount;
static double g_nextKeyAt;
static int g_lit = -1;
static double g_litUntil;
static double g_nextDraw;
static int g_matched = -1;      /* the list entry the arrows completed */
static double g_lastSentAt, g_wrongUntil;
static LONG g_heldAtFirstArrow;
/* the pointer's tip over the keys (keys.cpp reads the presses); the keys in keypad units (-0.5 .. 0.5 across, v up) */
static KeyPress g_press;
static const KeyRect kKeys[4] = {{0, 0.31f, 0.15f, 0.15f}, {0.31f, 0, 0.15f, 0.15f}, {0, -0.31f, 0.15f, 0.15f}, {-0.31f, 0, 0.15f, 0.15f}};
static bool g_stickArmed = true;
static int g_pressLogs;
/* the last keypad frame and fingertip (local), for the lab's key presses */
static StratInput g_lastIn;

bool StratOpen() { return g_open; }
static bool g_termKeys; /* the keys are a terminal's (StratTerminalKeys) */

bool StratKeyFrame(int key, V3* centre, V3* normal)
{
    if ((!g_open && !g_termKeys) || !g_lastIn.padValid || key < 0 || key > 3) return false;
    float s = g_cfg.keypadSize;
    *centre = g_lastIn.c + g_lastIn.right * (kKeys[key].u * s) + g_lastIn.up * (kKeys[key].v * s);
    *normal = g_lastIn.n;
    return true;
}
bool StratBallInHand()
{
    bool holding = g_selection == 4 || g_selection == 5;
    return g_ready && holding && (g_open || NowSeconds() - g_releasedAt < 1.5);
}
/* a moment after the code completes (the game takes its last arrow, then puts the ball in hand) */
bool StratCocked() { return g_open && g_ready && (g_selection == 4 || g_selection == 5) && NowSeconds() - g_readyAt > 0.02; }

static bool HandsFull() { return g_open && NowSeconds() - g_openedAt > 1.3 && g_selection >= 1 && g_selection <= 3 && GameState() == HF_STATE_MISSION; }

static int Matches(const Strat& s)
{
    if (g_inputCount > s.len) return 0;
    for (int i = 0; i < g_inputCount; i++)
        if (s.dirs[i] != g_input[i]) return 0;
    return g_inputCount == s.len ? 2 : 1;
}

static void DrawKeypad()
{
    Canvas c = {g_keypadPx, KP, KP};
    const uint32_t yellow = RGBA(255, 228, 0, 255);
    /* the keys that continue a code still possible: they glow (from the second arrow on) */
    bool hint[4] = {false, false, false, false};
    if (g_cfg.arrowHints && g_inputCount > 0 && !g_ready && NowSeconds() >= g_wrongUntil)
        for (int i = 0; i < g_listCount; i++)
            if (Matches(g_list[i]) == 1) hint[g_list[i].dirs[g_inputCount]] = true;
    /* a faint round base under the keys: the projector they stand on (made once) */
    static uint32_t base[KP * KP];
    static bool made;
    if (!made)
    {
        Canvas b = {base, KP, KP};
        Clear(b, RGBA(0, 0, 0, 0));
        for (int y = 0; y < KP; y++)
            for (int x = 0; x < KP; x++)
            {
                float dx = (x - KP * 0.5f) / (KP * 0.5f), dy = (y - KP * 0.5f) / (KP * 0.5f), d = sqrtf(dx * dx + dy * dy);
                if (d < 0.98f) Put(b, x, y, RGBA(20, 40, 52, (int)(90 * (1 - d * d))));
            }
        made = true;
    }
    memcpy(g_keypadPx, base, sizeof base);
    for (int k = 0; k < 4; k++)
    {
        int cx = (int)((kKeys[k].u + 0.5f) * KP), cy = (int)((0.5f - kKeys[k].v) * KP), half = (int)(kKeys[k].hu * KP);
        bool lit = g_lit == k && NowSeconds() < g_litUntil;
        bool hover = g_press.hover == k && !lit;
        if (hint[k] && !lit) Frame(c, cx - half - 9, cy - half - 9, cx + half + 9, cy + half + 23, 6, RGBA(255, 228, 0, 120));
        DrawKeyCap(c, cx, cy, half, half, lit, hover, yellow);
        Arrow(c, (float)cx, (float)cy, half * 0.62f, k, lit ? RGBA(30, 24, 0, 255) : hint[k] ? RGBA(255, 236, 90, 255) : RGBA(255, 244, 200, 255));
    }
    /* the fingertip: a dot over the keypad, bigger the higher it is, yellow when about to touch */
    if (g_press.nearKeys && g_press.z < 0.08f && fabsf(g_press.u) < 0.6f && fabsf(g_press.v) < 0.6f)
    {
        float x = (g_press.u + 0.5f) * KP, y = (0.5f - g_press.v) * KP;
        float r = 7 + Clampf(g_press.z, 0, 0.08f) * 220;
        uint32_t col = g_press.z < 0.025f ? RGBA(255, 230, 40, 230) : RGBA(230, 240, 255, 170);
        Disc(c, x, y, r + 3, RGBA(0, 0, 0, 150));
        Disc(c, x, y, r, col);
    }
}

/* text and arrows with a soft dark shadow under them: legible against a bright sky, with no panel behind */
static void ShadowText(Canvas& c, int x, int y, const char* s, int scale, uint32_t v)
{
    Text(c, x + scale / 2 + 1, y + scale / 2 + 1, s, scale, RGBA(0, 0, 0, 150));
    Text(c, x, y, s, scale, v);
}
static void ShadowArrow(Canvas& c, float x, float y, float size, int dir, uint32_t v)
{
    Arrow(c, x + 1.5f, y + 1.5f, size, dir, RGBA(0, 0, 0, 150));
    Arrow(c, x, y, size, dir, v);
}

static void DrawHologram()
{
    Canvas c = {g_holoPx, HW, HH};
    Clear(c, RGBA(0, 0, 0, 0));
    /* only the text and the arrows, see-through (0.9's framed blue screen was too big and hid the view). 0.12 uploaded
     * the colours properly (premultiplied) for the first time, and the faint entries became hard to read: brighter now,
     * and shadowed. */
    /* the menu open and no ball in hand: something is being carried (a shell, a canister), and the game calls nothing then.
     * (The 0.26 session: two codes put in with a carried item, the ball never came, and the throw fired the sidearm.) */
    bool full = HandsFull();
    const uint32_t glow = RGBA(150, 230, 255, 225), dim = RGBA(120, 165, 185, 150), ok = RGBA(130, 255, 160, 240),
        yellow = RGBA(255, 228, 0, 240), next = RGBA(255, 250, 200, 255);
    /* what was entered, big */
    bool wrong = NowSeconds() < g_wrongUntil;
    if (full)
    {
        ShadowText(c, 16, 8, "HANDS FULL?", 4, RGBA(255, 190, 70, 240));
        ShadowText(c, 16, 42, "CARRYING SOMETHING: CLICK THE RIGHT STICK", 2, RGBA(255, 220, 150, 240));
    }
    else if (wrong) ShadowText(c, 16, 14, "WRONG CODE", 4, RGBA(255, 90, 70, 240));
    else if (g_ready) ShadowText(c, 16, 14, "READY - THROW", 4, ok);
    else if (g_inputCount == 0) ShadowText(c, 16, 14, "STRATAGEM", 4, glow);
    for (int i = 0; i < g_inputCount && !g_ready && !full; i++) ShadowArrow(c, 320.0f + i * 22, 28, 9, g_input[i], yellow);
    /* the codes: what you entered in yellow, the arrow to press next bigger and bright */
    /* (ten rows at full size; more of them, smaller) */
    int y = 62, step = g_listCount <= 10 ? 31 : (HH - 62) / g_listCount, big = step >= 27 ? 3 : 2;
    float arrow = big == 3 ? 10.0f : 7.5f, apart = big == 3 ? 24.0f : 19.0f, mid = big == 3 ? 13.0f : 10.0f;
    for (int i = 0; i < g_listCount; i++, y += step)
    {
        const Strat& s = g_list[i];
        int m = Matches(s);
        uint32_t col = m == 2 ? ok : m == 1 ? glow : dim;
        char name[32];
        snprintf(name, sizeof name, "%s", s.name);
        for (size_t n = strlen(name); n > 1 && TextWidth(name, big) > 252; ) name[--n] = 0;
        /* cooling down: the time left in place of its code; used up: so; limited uses: how many are left, at the right */
        double left;
        int usesLeft;
        Left(s, NowSeconds(), &left, &usesLeft);
        if (usesLeft == 0 || left > 0.5) col = dim;
        ShadowText(c, 8, y + 4, name, big, col);
        if (usesLeft == 0) ShadowText(c, 264, y + (big == 3 ? 6 : 4), "USED UP", 2, RGBA(255, 120, 90, 200));
        else if (left > 0.5)
        {
            char t[16];
            snprintf(t, sizeof t, "%d:%02d", (int)left / 60, (int)left % 60);
            ShadowText(c, 264, y + 4, t, big, RGBA(255, 170, 90, 230));
        }
        else
            for (int k = 0; k < s.len; k++)
            {
                bool done = m >= 1 && k < g_inputCount, upNext = m == 1 && k == g_inputCount && !g_ready;
                ShadowArrow(c, 274.0f + (float)k * apart, (float)y + mid, upNext ? arrow * 1.2f : arrow, s.dirs[k], done ? yellow : upNext ? next : col);
            }
        if (usesLeft > 0)
        {
            char t[8];
            snprintf(t, sizeof t, "X%d", usesLeft);
            ShadowText(c, HW - 8 - TextWidth(t, 2), y + (big == 3 ? 8 : 4), t, 2, col);
        }
    }
    if (g_listCount == 0) ShadowText(c, 12, 70, "CODES NOT READ YET", 2, dim);
}

/* What each picture shows, as a number: it is drawn again only when that changes - 0.36.1 drew both 30 times a second while
 * the menu was open, about 2 ms of the game thread's frame (a user's log). The finger's dot moves the keypad's in 1.5 px steps. */
static uint64_t Fnv(uint64_t h, int64_t v)
{
    for (int i = 0; i < 8; i++, v >>= 8) h = (h ^ (uint8_t)v) * 1099511628211ull;
    return h;
}
static uint64_t Common(double now)
{
    uint64_t h = Fnv(1469598103934665603ull, g_ready + 2 * (now < g_wrongUntil) + 4 * g_cfg.arrowHints);
    h = Fnv(h, g_inputCount);
    for (int i = 0; i < g_inputCount; i++) h = Fnv(h, g_input[i]);
    for (int i = 0; i < g_listCount; i++) h = Fnv(h, g_list[i].type);
    return Fnv(h, g_listCount);
}
static uint64_t KeypadLook(double now)
{
    uint64_t h = Fnv(Common(now), now < g_litUntil ? g_lit : -1);
    h = Fnv(h, g_press.hover);
    if (g_press.nearKeys && g_press.z < 0.08f && fabsf(g_press.u) < 0.6f && fabsf(g_press.v) < 0.6f)
        h = Fnv(Fnv(Fnv(h, lroundf(g_press.u * 256)), lroundf(g_press.v * 256)), lroundf(g_press.z * 1000));
    return h;
}
static uint64_t HoloLook(double now)
{
    uint64_t h = Fnv(Common(now), HandsFull());
    for (int i = 0; i < g_listCount; i++)
    {
        double left;
        int uses;
        Left(g_list[i], now, &left, &uses);
        h = Fnv(Fnv(h, left > 0.5 ? (int64_t)left : -1), uses);
    }
    return h;
}
static uint64_t g_keypadShown, g_holoShown; /* (0: draw it) */
static void DrawChanged(double now, bool holo)
{
    uint64_t k = KeypadLook(now), h = holo ? HoloLook(now) : 0;
    if (k != g_keypadShown) { DrawKeypad(); XrSetOverlayImage(OVL_KEYPAD, g_keypadPx); g_keypadShown = k; }
    if (holo && h != g_holoShown) { DrawHologram(); XrSetOverlayImage(OVL_HOLOGRAM, g_holoPx); g_holoShown = h; }
}

/* An arrow pressed. 0.8 took the game's held item changing for "the code is complete" - but the game swaps the
 * weapon for the stratagem device as soon as the menu opens (0.8 log: selection 1 -> 5 half a second after), so it
 * showed READY at once and locked the keys. Now the arrows are matched against the loadout's codes, as the game does:
 * a full code is complete; arrows no code starts with are wrong, and the game starts over, so the keypad does too. */
static void Press(int k)
{
    double now = NowSeconds();
    if (now < g_wrongUntil) return;
    g_lit = k;
    g_litUntil = now + 0.18;
    XrHaptic(1, 0.55f, 0.03f);
    if (g_inputCount == 0) g_heldAtFirstArrow = g_heldChanges;
    if (g_inputCount < 12) g_input[g_inputCount++] = k;
    if (g_queueCount < 12) g_queue[g_queueCount++] = k;
    if (!g_listCount) return;
    bool any = false;
    for (int i = 0; i < g_listCount; i++)
    {
        int m = Matches(g_list[i]);
        if (m == 2) g_matched = i;
        any |= m >= 1;
    }
    if (!any && Elsewhere(g_input, g_inputCount))
    {
        any = true;
        if (g_listCount && Matches(g_list[g_listCount - 1]) == 2) g_matched = g_listCount - 1;
    }
    if (!any)
    {
        g_wrongUntil = now + 0.45;
        XrHaptic(1, 0.9f, 0.15f);
        LOG("stratagem: no code starts with those %d arrows; starting over", g_inputCount);
    }
}

static void SendQueued()
{
    if (!g_queueCount || NowSeconds() < g_nextKeyAt) return;
    int k = g_queue[0];
    for (int i = 1; i < g_queueCount; i++) g_queue[i - 1] = g_queue[i];
    g_queueCount--;
    const Key& vk = k == K_UP ? g_cfg.keyUp : k == K_DOWN ? g_cfg.keyDown : k == K_LEFT ? g_cfg.keyArrowLeft : g_cfg.keyArrowRight;
    InputTap(vk, 45);
    g_nextKeyAt = NowSeconds() + 0.09;
    g_lastSentAt = NowSeconds();
}

static void Open()
{
    g_open = true;
    g_ready = false;
    g_matched = -1;
    g_wrongUntil = 0;
    g_openedAt = NowSeconds();
    g_inputCount = g_queueCount = 0;
    KeyPressReset(g_press);            /* a fingertip already on the keys as they come up does not press */
    g_stickArmed = false;              /* nor a stick already pushed */
    InputHold(g_cfg.keyStratagem, true);
    g_nextKeyAt = g_openedAt + 0.12; /* the game's menu opens first */
    g_keypadShown = g_holoShown = 0;
    XrHaptic(0, 0.35f, 0.04f);
    if (NowSeconds() >= g_nextLoad || g_listCount == 0) { LoadList(true); g_nextLoad = NowSeconds() + 20; }
}

static void Close(const StratInput& in)
{
    bool cocked = StratCocked();
    g_open = false;
    g_queueCount = 0;
    InputHold(g_cfg.keyStratagem, false);
    g_releasedAt = NowSeconds();
    if (g_ready && in.play && g_selection >= 1 && g_selection <= 3) LOG("stratagem: no ball came into the hand (carrying something?): nothing thrown");
    else if (g_ready && in.play)
    {
        /* the throw: the fire key, held since the ball came (the game's throw wound up), lets go once the game's aim
         * points the left hand's way (game.cpp) - the ball leaves at once, as a grenade held on X does. A ball let go
         * the moment it came gets a fire tap. */
        LOG("stratagem: thrown (%.1f m/s, %s)", (double)Len(in.leftVelWorld), cocked ? "wound up" : "a tap");
        ThrowRelease(in.leftVelWorld, cocked ? THROW_FIRE_HELD : THROW_FIRE_TAP);
    }
    else if (g_inputCount && !g_ready) LOG("stratagem: let go before a code completed (%d arrows): cancelled", g_inputCount);
    XrSetOverlay(OVL_KEYPAD, false, {}, 0);
    XrSetOverlay(OVL_HOLOGRAM, false, {}, 0);
    PointerShow(false, {}, {}, {}, NULL);
}


static double g_letGoAt = -1;
static V3 g_letGoVel;
void StratTick(const StratInput& live)
{
    StratInput in = live;
    double now = NowSeconds();
    if (in.combo && !g_open && now - g_releasedAt > 0.3)
    {
        Open();
        if (in.padValid && g_pressLogs < 40)
            LOG("stratagem: the keys %.0f cm from the eye, %.0f cm below it; the pointer's tip %.0f cm from them", (double)(Len(in.c - in.eye) * 100),
                (double)((in.eye.y - in.c.y) * 100), (double)(Len(in.tip - in.c) * 100));
    }
    else if (!in.combo && g_open)
    {
        /* let go right after the last arrow, the arm already swinging: the throw waits for that arrow to reach the game */
        if (g_letGoAt < 0) { g_letGoAt = now; g_letGoVel = in.leftVelWorld; }
        in.leftVelWorld = g_letGoVel;
        if (g_ready || g_matched < 0 || now - g_letGoAt > 0.3) Close(in);
    }
    if (in.combo || !g_open) g_letGoAt = -1;
    if (!g_open) { SendQueued(); return; }

    /* a wrong code: start over once the error has shown */
    if (g_wrongUntil > 0 && now >= g_wrongUntil && g_queueCount == 0) { g_inputCount = 0; g_wrongUntil = 0; }
    /* the code complete: its last arrow sent and taken (or, codes unknown, the game's held item changing after the
     * arrows) - the ball is in hand */
    bool sent = g_queueCount == 0 && now - g_lastSentAt > 0.06; /* (its key is down 45 ms) */
    if (!g_ready && sent && (g_matched >= 0 || (g_listCount == 0 && g_inputCount >= 2 && g_heldChanges != g_heldAtFirstArrow)))
    {
        g_ready = true;
        g_readyAt = now;
        XrHaptic(0, 0.8f, 0.12f);
        XrHaptic(1, 0.4f, 0.06f);
        LOG("stratagem: %s called (%d arrows); held now %016llx, selection %u", g_matched >= 0 ? g_list[g_matched].name : "a stratagem",
            g_inputCount, (unsigned long long)g_heldResource, g_selection);
    }

    /* keys: the pointer's tip coming down onto a key presses it once (keys.cpp); the key under the tip lights up while it
     * hovers, and a dot shows where it is - on the keypad, and at the tip itself. The keys follow the arm (0.13 held
     * them still while the tip was near: they could stay where the arm had been, the 0.13 test's keys "closer to the
     * HMD than the controller"). */
    g_lastIn = in;
    bool keys = in.padValid && in.tipValid && !g_ready;
    if (keys)
    {
        KeyPanel pad = {in.c, in.right, in.up, in.n, g_cfg.keypadSize, 0.5f, 0.5f};
        int slidesBefore = g_press.slides;
        int pressed = KeyPressTrack(g_press, pad, in.tip, kKeys, 4, now);
        static double nextLabLog;
        if (LabActive() && now >= nextLabLog)
        {
            nextLabLog = now + 0.25;
            LOG("lab: the tip over the keypad: u %.2f v %.2f (keys), %.1f cm up; hover %d, armed %d", (double)g_press.u, (double)g_press.v,
                (double)(g_press.z * 100), g_press.hover, g_press.armed);
        }
        if (pressed >= 0)
        {
            if (g_pressLogs++ < 40)
                LOG("stratagem: key %c pressed by the finger (%.1f cm above the pad%s)", "URDL"[pressed], (double)(g_press.z * 100),
                    g_press.slides != slidesBefore ? ", slid on from the last key" : "");
            Press(pressed);
        }
    }
    else
    {
        g_press.prevZ = 1;
        g_press.hover = -1;
        g_press.downKey = -1;
        g_press.nearKeys = false;
    }
    PointerShow(in.tipValid && !g_ready, in.tipFrom, in.tip, in.eye, keys ? &g_press : NULL);
    /* the right stick: a flick is an arrow (the game's own way on a gamepad) */
    float sx = in.stick.x, sy = in.stick.y, sm = sqrtf(sx * sx + sy * sy);
    if (sm < 0.35f) g_stickArmed = true;
    else if (sm > 0.75f && g_stickArmed && !g_ready)
    {
        g_stickArmed = false;
        int k = fabsf(sy) >= fabsf(sx) ? (sy > 0 ? K_UP : K_DOWN) : (sx > 0 ? K_RIGHT : K_LEFT);
        if (g_pressLogs++ < 40) LOG("stratagem: key %c by the right stick", "URDL"[k]);
        Press(k);
    }
    SendQueued();

    /* where they show: the keypad on the arm, where the map is; the hologram up and beyond it, facing the eye */
    if (in.padValid)
    {
        XrSetOverlay(OVL_KEYPAD, true, Pose(in.right, in.up, in.n, in.c), g_cfg.keypadSize);
        /* the hologram, out of the keys' way (0.13: 8 cm over the keypad, in front of its up key): on the line from the
         * eye over the keypad turned 20 degrees up, 25 cm further than the keys; as wide as that distance needs to read
         * as 0.13's did at its own */
        V3 toPad = in.c - in.eye;
        float dist = Len(toPad) + 0.25f;
        V3 d = Norm(toPad, {0, 0, -1}), side = Norm(Cross(d, {0, 1, 0}), {1, 0, 0});
        V3 hc = in.eye + QRot(QAxisAngle(side, 20 * kDeg), d) * dist;
        V3 toEye = Norm(in.eye - hc, {0, 0, 1});
        V3 hr = Norm(Cross({0, 1, 0}, toEye), {1, 0, 0});
        V3 hu = Norm(Cross(toEye, hr), {0, 1, 0});
        XrSetOverlay(OVL_HOLOGRAM, true, Pose(hr, hu, toEye, hc), dist * 0.30f);
    }
    else
    {
        XrSetOverlay(OVL_KEYPAD, false, {}, 0);
        XrSetOverlay(OVL_HOLOGRAM, false, {}, 0);
    }
    if (now >= g_nextDraw)
    {
        DrawChanged(now, true);
        g_nextDraw = now + 1.0 / 30;
    }
}

/* At a terminal or a valve (terminal.cpp): the same four keys on the arm while it is turned to the face, in the map's
 * place, pressed as for a code (a tester: "could it work like the stratagem keypad?"). The key pressed this frame
 * (0 up .. 3 left), -1 none. */
int StratTerminalKeys(const StratInput& in, bool on)
{
    bool& shown = g_termKeys;
    double now = NowSeconds();
    if (g_open) { shown = false; return -1; } /* (the stratagem's own keys) */
    if (!on || !in.padValid || !in.tipValid)
    {
        if (shown) { shown = false; XrSetOverlay(OVL_KEYPAD, false, {}, 0); PointerShow(false, {}, {}, {}, NULL); }
        return -1;
    }
    if (!shown) { shown = true; KeyPressReset(g_press); g_inputCount = 0; g_keypadShown = 0; }
    g_lastIn = in; /* (the lab's key presses aim at it) */
    KeyPanel pad = {in.c, in.right, in.up, in.n, g_cfg.keypadSize, 0.5f, 0.5f};
    int pressed = KeyPressTrack(g_press, pad, in.tip, kKeys, 4, now);
    if (pressed >= 0) { g_lit = pressed; g_litUntil = now + 0.18; XrHaptic(1, 0.55f, 0.03f); }
    PointerShow(true, in.tipFrom, in.tip, in.eye, &g_press);
    XrSetOverlay(OVL_KEYPAD, true, Pose(in.right, in.up, in.n, in.c), g_cfg.keypadSize);
    if (now >= g_nextDraw)
    {
        DrawChanged(now, false);
        g_nextDraw = now + 1.0 / 30;
    }
    return pressed;
}

/* lab: the keypad and hologram images as BMPs (over grey, to see their alpha); input: that many arrows entered */
void StratDumpImages(const wchar_t* dir, int input)
{
    if (g_listCount == 0) LoadList(true);
    g_inputCount = 0;
    if (g_listCount && input > 0)
        for (int i = 0; i < input && i < g_list[0].len; i++) g_input[g_inputCount++] = g_list[0].dirs[i];
    g_lit = g_inputCount ? g_input[g_inputCount - 1] : -1;
    g_litUntil = NowSeconds() + 1;
    DrawKeypad();
    DrawHologram();
    wchar_t p[MAX_PATH];
    swprintf(p, MAX_PATH, L"%ls/keypad.bmp", dir);
    SaveBmp(p, g_keypadPx, KP, KP);
    swprintf(p, MAX_PATH, L"%ls/hologram.bmp", dir);
    SaveBmp(p, g_holoPx, HW, HH);
    g_inputCount = 0;
    g_lit = -1;
    LOG("lab: keypad and hologram images written (%d arrows entered)", input);
}

/* lab: arrows ("DDLURU") pressed as the keys do, the menu open */
void StratLabCode(const char* code)
{
    if (!g_open) { LOG("lab: the stratagem menu is not open"); return; }
    for (; *code; code++)
        if (const char* k = strchr("URDL", *code)) Press((int)(k - "URDL"));
}
