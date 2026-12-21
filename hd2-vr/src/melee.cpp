/* Melee by contact (0.42).
 *
 * The game's own melee is a box on the attacker's right hand ("attach_hand_r") that hurts what it goes through: as long and as broad as
 * the weapon, with its damage (static records in game.dll, one for each blow: HellForge's MeleeHitVolume). An attack's animation switches
 * it on and off on its way. In VR that came too late: the mod pressed the attack key as you swung, the game drew back for its own blow,
 * and by the time the box was there your arm had long gone by - a hit was a matter of speed and distance, not of what the blade met.
 *
 * The hand that box hangs on is yours already (the arm IK). So the mod switches it on itself, with the game's own function, for as long
 * as your swing goes: what the blade passes through is hit, where it passes, once a swing, by the game's own rules for armour and weak
 * spots. A gun swung as a club and a fist have theirs, smaller. The trigger is still the game's own attack. */
#include "common.h"

enum { VOLUME = 248, F_ID = 0, F_DAMAGE = 1, F_BOX = 9, F_HALF = 10, F_NODE = 13, F_AT = 14 };
/* each melee weapon's record (game.dll, build 25480438) and how long its blade is, metres (its model's) */
static const struct { uint64_t weapon; uint32_t rva; float length, head; } kBlades[] = { /* head: what strikes is the last that much (0: all of it) */
    {0xFCD8A6E67EAC635Aull, 0x3487690, 1.00f}, /* CQC-2 Saber */
    {0x75816077C139C850ull, 0x348C790, 0.70f}, /* CQC-5 Combat Hatchet */
    {0xBF4CFD2AEABFB5A4ull, 0x3486C10, 1.40f}, /* CQC-9 Defoliation Tool */
    {0xE3B6AEDD07FCB464ull, 0x348C390, 1.20f}, /* CQC-19 Stun Lance */
    {0x5F3EC9BDA2BD8553ull, 0x3487E90, 1.00f, 0.30f}, /* CQC-20 Breaching Hammer */
    {0x52CDBFBACA3CB397ull, 0x3489890, 0.80f}, /* CQC-30 Stun Baton */
    {0x792D5D2A340FD6E6ull, 0x3487890, 0.80f}, /* CQC-42 Machete */
    {0x7E1F76163C667E4Bull, 0x348A690, 0.90f}, /* CQC-73 Entrenchment Tool */
    {0xE85E623F93F96FB3ull, 0x348A690, 0.90f}, /* CQC-72 Entrenchment Tool, the one found on the ground: no blow of its own in the game's files */
    {0xB0F1B354BA1D38D8ull, 0x3489C90, 2.20f}, /* CQC-1 One True Flag */
};
static const uint32_t kClub = 0x348B590;       /* any gun's blow */
static const uintptr_t kStop = 0x7D3C50, kManager = 0x3326830;
typedef void (*StopFn)(uint64_t unused, uint32_t entity, const void* volume);

static uintptr_t g_game;        /* game.dll; 1: another build */
static struct Blow { bool on; double since, slowSince; uint32_t entity; uint32_t rec[VOLUME / 4]; } g_blow[2];
static volatile LONG g_hits;    /* HF_ON_DAMAGE while a blow was on */
static uint32_t g_statBlows, g_statHits;

/* his entity has a place in the game's list of attackers */
static bool Listed(uint32_t me)
{
    if (!g_game) g_game = strcmp(g_hf->build_id(), "25480438") ? 1 : g_hf->module_base("game.dll", NULL);
    uintptr_t m = 0, map = 0;
    uint32_t h[3]; /* places, the empty one's mark, the step */
    if (g_game <= 1 || !me || g_hf->read(g_game + kManager, &m, 8) || !m || g_hf->read(m + 0x30, &map, 8) || !map || g_hf->read(m + 0x38, h, 12) || !h[0] || h[0] > 1u << 20) return false;
    for (uint32_t i = 0; i < h[0]; i++)
    {
        uint32_t e = 0;
        if (g_hf->read(map + 8ull * ((i + h[2] * me) & (h[0] - 1)), &e, 4)) return false;
        if (e == me) return true;
        if (e == h[1]) return false;
    }
    return false;
}

/* The box for what the hand holds. club: a gun swung (its length ahead of the hand), or a fist (0). */
static bool Make(uint64_t weapon, float club, int hand, uint32_t* rec)
{
    uint32_t rva = kClub;
    float length = 0, head = 0;
    for (const auto& b : kBlades) if (b.weapon == weapon) { rva = b.rva; length = b.length; head = b.head; }
    if (g_hf->read(g_game + rva, rec, VOLUME)) return false;
    float* f = (float*)rec;
    /* (the record read is one: a small box or ball, on a node, with a damage type) */
    if (rec[F_DAMAGE] < 500 || rec[F_DAMAGE] > 700 || !(f[F_HALF] > 0.01f && f[F_HALF] < 3)) return false;
    rec[F_ID] = 0x48443200u + (uint32_t)hand; /* (a name of its own: the game's blow beside it keeps its) */
    rec[F_NODE] = IdString32(hand ? "attach_hand_r" : "attach_hand_l"); /* (left-handed, the gun's node is in the left hand with it) */
    rec[F_BOX] = 1;
    if (length > 0 && head > 0)
    {
        /* a hammer: only its head - not the shaft in your hands (0.42 had the whole of it: "I don't see it too related with the hitbox") */
        f[F_HALF] = 0.14f; f[F_HALF + 1] = 0.22f; f[F_HALF + 2] = head * 0.5f + 0.04f;
        f[F_AT] = 0; f[F_AT + 1] = 0; f[F_AT + 2] = length - head * 0.5f;
    }
    else if (length > 0)
    {
        /* a blade stands up from the hand (+Z, its edge to +Y); the game's own box reaches a good deal past it */
        f[F_HALF] = fmaxf(f[F_HALF], 0.12f); f[F_HALF + 1] = 0.22f; f[F_HALF + 2] = length * 0.5f + 0.08f;
        f[F_AT] = 0; f[F_AT + 1] = 0.02f; f[F_AT + 2] = length * 0.5f;
    }
    else if (club > 0)
    {
        /* a gun lies ahead of it (+Y), its stock behind */
        f[F_HALF] = 0.14f; f[F_HALF + 1] = club * 0.5f + 0.2f; f[F_HALF + 2] = 0.2f;
        f[F_AT] = 0; f[F_AT + 1] = club * 0.5f - 0.1f; f[F_AT + 2] = 0.08f;
    }
    else
    {
        f[F_HALF] = f[F_HALF + 1] = f[F_HALF + 2] = 0.2f;
        f[F_AT] = f[F_AT + 1] = f[F_AT + 2] = 0;
    }
    return true;
}

static void Stop(int h)
{
    Blow& b = g_blow[h];
    if (!b.on) return;
    b.on = false;
    if (Listed(b.entity)) ((StopFn)(g_game + kStop))(0, b.entity, b.rec);
    LONG hits = InterlockedExchange(&g_hits, 0);
    g_statBlows++;
    g_statHits += hits > 0;
    static int logs;
    if (logs++ < 60) LOG("melee: the %s hand's blow over after %.2f s: %s", h ? "right" : "left", NowSeconds() - b.since, hits > 0 ? "hit" : "nothing met");
}
bool MeleeReady() { return g_cfg.meleeContact && Listed(g_avatar.entity) && hf_fn_MeleeHitVolumeStart(g_mod) != NULL; }
void MeleeEnd() { Stop(0); Stop(1); }

/* Each frame of play, for each hand: how fast what it strikes with goes (its tip), m/s, whether it strikes (game.cpp says what is no
 * blow); the weapon in it, or how far a gun reaches ahead. */
void MeleeHand(int h, bool strikes, float speed, uint64_t weapon, float club)
{
    Blow& b = g_blow[h];
    double now = NowSeconds();
    if (b.on)
    {
        if (speed > 0.45f * g_cfg.meleeSpeed) b.slowSince = now;
        if (!strikes || now - b.slowSince > 0.06 || now - b.since > 0.7 || b.entity != g_avatar.entity) Stop(h);
        return;
    }
    if (!strikes || speed < g_cfg.meleeSpeed || now - b.since < 0.25) return;
    HfFn_MeleeHitVolumeStart start = hf_fn_MeleeHitVolumeStart(g_mod);
    if (!start || !Listed(g_avatar.entity) || !Make(weapon, club, h, b.rec)) return;
    b.on = true;
    b.since = b.slowSince = now;
    b.entity = g_avatar.entity;
    InterlockedExchange(&g_hits, 0);
    start(0, b.entity, b.rec);
    static int logs;
    const float* f = (const float*)b.rec;
    if (logs++ < 60) LOG("melee: the %s hand strikes at %.1f m/s: %s, damage %u, a box %.0f x %.0f x %.0f cm on the hand", h ? "right" : "left", (double)speed,
        weapon && WeaponsName(weapon)[0] ? WeaponsName(weapon) : club > 0 ? "the gun as a club" : "a fist", b.rec[F_DAMAGE], (double)(f[F_HALF] * 200), (double)(f[F_HALF + 1] * 200), (double)(f[F_HALF + 2] * 200));
}

/* something was hurt (any thread): by a blow, if one is on and it is close to the hand */
static void Hurt(HfMod* mod, const HfDamageEvent* e, void* user)
{
    (void)mod; (void)user;
    if (!g_blow[0].on && !g_blow[1].on) return;
    if ((e->target & 0x3FFFFF) == (g_avatar.entity & 0x3FFFFF) || e->kind == 0 || e->kind == 1 || e->kind == 2 || e->kind == 4) return;
    V3 at = {e->position[0], e->position[1], e->position[2]}, hand;
    for (int h = 0; h < 2; h++)
        if (g_blow[h].on && BodyAttachWorld(h, &hand, NULL) && (Len(at) < 0.01f || Len(at - hand) < 3.0f))
        {
            InterlockedIncrement(&g_hits);
            XrHaptic(h, 1.0f, 0.08f); /* (it met something) */
            break;
        }
}
void MeleeInstall(HfMod* mod)
{
    if (hf_on_damage(mod, Hurt, NULL, 0)) LOG("melee: hits are not heard of (no kick in the hand)");
}
void MeleeStats()
{
    if (g_statBlows) LOG("melee: %u blows, %u of them met something", g_statBlows, g_statHits);
    g_statBlows = g_statHits = 0;
}
