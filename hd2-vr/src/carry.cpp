/* What the Helldiver wears and carries, and what of it is drawn.
 *
 * His own unit (107 nodes) has no meshes: it is the skeleton the game moves, hits and ragdolls. What you see of him are units
 * linked under it: each piece of his armour its own unit with a skeleton of its own that follows his (the helmet, the chest,
 * each shoulder, each arm with its sleeve and glove, the cape, ...), his guns (in a hand, or put away on his back and hip, each
 * with its sight, magazine and the like linked under it), a backpack. Linked children: his +0x1D8 the newest, each child's
 * +0x1E0 the one before it, its +0x1D0 the parent (2026-12-17 lab).
 *
 * GUNS ON YOUR BACK (hide_back=): a gun put away on his back (node 30) or hip (11) is not drawn: with the eye in his head a big one
 * (an autocannon, a recoilless) crossed the view as the head turned or looked down. YOUR BODY (body=): hands only - nothing of him
 * is drawn but his hands and what they hold: every piece and what hangs on him hidden, and in the two arm pieces every bone but the
 * hand's and fingers' drawn as a point inside the wrist. Only what is drawn changes: his own skeleton, the one hit and moved, is
 * never touched; and as soon as he is seen from outside (a scene, a car from behind, third person, a death) all of him is back.
 *
 * Hidden through the game's own Unit.set_unit_visibility in its Lua (the native call behind it with a unit's handle hid nothing in
 * the lab). Lua knows units only as its own values: all the world's units are gone through once a change, each matched by
 * what its value holds (HD2VR_ID, lua.cpp) against the units wanted - never an engine call with a value made up here. */
#include "common.h"

static HfFn_UnitResourceName g_resName;

/* the links seen (stim.cpp's WorldLinkUnit hook): which node a gun was linked to */
struct Link { void* child; uint32_t handle; void* parent; uint16_t node; };
static Link g_ring[512];
static volatile LONG g_ringN;
static SRWLOCK g_ringLock = SRWLOCK_INIT;

void CarryLinked(void* world, void* child, int32_t childNode, void* parent, uint16_t parentNode)
{
    (void)world; (void)childNode;
    if (!child || !parent) return;
    uint32_t handle = 0;
    g_hf->read((uintptr_t)child + 8, &handle, 4);
    AcquireSRWLockExclusive(&g_ringLock);
    LONG n = g_ringN;
    g_ring[n % 512] = {child, handle, parent, parentNode};
    g_ringN = n + 1;
    ReleaseSRWLockExclusive(&g_ringLock);
}

static uint64_t ResOf(uint32_t handle) { return handle && g_resName ? g_resName(handle) : 0; }
static bool IsHand(int node) { return node >= 0 && (node == g_avatar.arm[0][3] || node == g_avatar.arm[1][3]); }

/* resources seen in a hand: guns (a grenade, the stratagem ball, a syringe too - they leave him as they go) */
static uint64_t g_weapons[24];
static int g_weaponsN;
static bool KnownWeapon(uint64_t res)
{
    for (int i = 0; i < g_weaponsN; i++) if (g_weapons[i] == res) return true;
    return false;
}

/* ---- his children ---- */
enum { K_HAND, K_GUN, K_ARM, K_OTHER };
struct Kid { void* p; uint32_t handle; uint64_t res; int node, kind, arm; void* owner; }; /* owner: the child of his this hangs under (itself if one) */
static const int kMaxKids = 96;

static int ChildrenOf(void* parent, void** out, int max)
{
    void* c = NULL;
    int n = 0;
    if (g_hf->read((uintptr_t)parent + 0x1D8, &c, 8)) return 0;
    while (c && n < max)
    {
        void* par = NULL;
        if (g_hf->read((uintptr_t)c + 0x1D0, &par, 8) || par != parent) break;
        for (int i = 0; i < n; i++) if (out[i] == c) return n; /* (a loop) */
        out[n++] = c;
        if (g_hf->read((uintptr_t)c + 0x1E0, &c, 8)) break;
    }
    return n;
}

/* the node a child of his was linked to, by the newest link seen (-1: none seen) */
static int NodeOf(void* me, void* child)
{
    int node = -1;
    AcquireSRWLockShared(&g_ringLock);
    LONG n = g_ringN;
    for (LONG k = n - 1; k >= 0 && k >= n - 512; k--)
    {
        const Link& l = g_ring[k % 512];
        if (l.child == child) { node = l.parent == me ? (int)l.node : -1; break; }
    }
    ReleaseSRWLockShared(&g_ringLock);
    return node;
}

/* ---- the arm pieces: their bones but the hand's drawn as a point in the wrist ---- */
struct ArmCut { uintptr_t sg, mats; int count, wrist[2], n; int16_t nodes[64]; int8_t to[64]; };
static ArmCut g_cut[2][4];
static volatile LONG g_cutN[2], g_cutFront;
static struct Piece { void* p; uint32_t handle; int wrist[2], n; int16_t nodes[64]; int8_t to[64]; } g_pieces[8];
static int g_piecesN;
static void* g_piecesOf;     /* the Helldiver they were worked out for */

typedef uintptr_t (*GraphFn)(uintptr_t unit);
static uintptr_t BlockOf(void* unit)
{
    uintptr_t table = 0, graph = 0;
    if (!unit || g_hf->read((uintptr_t)unit, &table, 8) || g_hf->read(table + 0xE8, &graph, 8) || !graph) return 0;
    uintptr_t sg = ((GraphFn)graph)((uintptr_t)unit);
    return sg ? sg + 0x10 : 0;
}

/* A piece with his hands in it (an arm with its sleeve and glove, or a glove alone): its bones are not a skeleton of their own (their
 * parents mostly none: 2026-12-17 lab) but copies of his, each drawn where one of his is. So each is matched to the bone of his with
 * the same place and turn; what matches a wrist or a finger stays, the rest (arm, shoulder, chest) goes to a point in the nearer
 * wrist; the piece's root and what stands at it (its mesh's own nodes) are left as they are. false: no hand in it. */
static bool HandPiece(uint32_t handle, Piece* out)
{
    int count = (int)g_eng.nodeCount(handle), bodyN = BodyNodeCount();
    if (count < 8 || count > 64 || bodyN <= 0 || bodyN > 160 || g_avatar.arm[0][2] < 0 || g_avatar.arm[1][2] < 0) return false;
    static V3 bp[160];
    static M3 br[160];
    static int8_t hand[160];    /* -1 none, else the hand whose bones it is among */
    for (int b = 0; b < bodyN; b++)
    {
        if (!BodyNodeWorld(b, &bp[b], &br[b])) return false;
        hand[b] = BodyNodeUnder(b, g_avatar.arm[0][2]) ? 0 : BodyNodeUnder(b, g_avatar.arm[1][2]) ? 1 : -1;
    }
    V3 root{}, at[64];
    int kept = 0;
    out->wrist[0] = out->wrist[1] = -1;
    out->n = 0;
    for (int i = 0; i < count; i++)
    {
        const float* m = g_eng.worldPose(handle, i);
        float w[16];
        if (!m || g_hf->read((uintptr_t)m, w, sizeof w)) return false;
        V3 p = {w[12], w[13], w[14]};
        at[i] = p;
        M3 r = MNormRows({{{w[0], w[1], w[2]}, {w[4], w[5], w[6]}, {w[8], w[9], w[10]}}});
        if (i == 0) { root = p; continue; }
        if (Len(p - root) < 0.01f) continue;
        int best = -1;
        float bestTurn = -10;
        for (int b = 0; b < bodyN; b++)
        {
            if (Len(bp[b] - p) > 0.003f) continue;
            float turn = Dot(br[b].r[0], r.r[0]) + Dot(br[b].r[1], r.r[1]) + Dot(br[b].r[2], r.r[2]);
            if (turn > bestTurn) { bestTurn = turn; best = b; }
        }
        bool exact = best >= 0 && bestTurn > 2.97f, keep = exact && hand[best] >= 0;
        if (!exact) for (int b = 0; b < bodyN && !keep; b++) keep = hand[b] >= 0 && Len(bp[b] - p) < 0.01f;
        for (int h = 0; h < 2; h++) if (exact && best == g_avatar.arm[h][2]) out->wrist[h] = i;
        if (keep) kept++;
        else if (out->n < 64) out->nodes[out->n++] = (int16_t)i;
    }
    if (kept < 8 || (out->wrist[0] < 0 && out->wrist[1] < 0)) return false;
    /* (a bone to the nearer of the wrists the piece has) */
    for (int k = 0; k < out->n; k++)
    {
        V3 p = at[out->nodes[k]];
        int to = out->wrist[0] < 0 ? 1 : out->wrist[1] < 0 ? 0 : Len(p - at[out->wrist[0]]) <= Len(p - at[out->wrist[1]]) ? 0 : 1;
        out->to[k] = (int8_t)to;
    }
    out->handle = handle;
    return true;
}

static void PublishCuts(bool on)
{
    LONG back = 1 - g_cutFront;
    int n = 0;
    for (int i = 0; on && i < g_piecesN && n < 4; i++)
    {
        const Piece& p = g_pieces[i];
        if (!p.n || g_eng.unitFromHandle(p.handle) != p.p) continue;
        uintptr_t block = BlockOf(p.p), mats = 0;
        if (!block || g_hf->read(block + 0x18, &mats, 8) || !mats) continue;
        ArmCut& c = g_cut[back][n++];
        c.sg = block;
        c.mats = mats;
        c.count = (int)g_eng.nodeCount(p.handle);
        c.wrist[0] = p.wrist[0];
        c.wrist[1] = p.wrist[1];
        c.n = p.n;
        memcpy(c.nodes, p.nodes, sizeof c.nodes);
        memcpy(c.to, p.to, sizeof c.to);
    }
    g_cutN[back] = n;
    InterlockedExchange(&g_cutFront, back);
}

static volatile LONG g_statSqueezed, g_statAfter, g_statDone;
/* each bone to the wrist's point, a thousandth of its size; one already squeezed (its axes that short) stays as it is */
static void Squeeze(const ArmCut& c, float* m)
{
    for (int k = 0; k < c.n; k++)
    {
        int wrist = c.wrist[c.to[k] & 1];
        if (c.nodes[k] <= 0 || c.nodes[k] >= c.count || wrist <= 0 || wrist >= c.count) continue;
        float* b = m + 16 * c.nodes[k];
        float wx = m[16 * wrist + 12], wy = m[16 * wrist + 13], wz = m[16 * wrist + 14];
        if (b[0] * b[0] + b[1] * b[1] + b[2] * b[2] > 1e-4f)
        {
            for (int r = 0; r < 3; r++) { b[4 * r] *= 0.001f; b[4 * r + 1] *= 0.001f; b[4 * r + 2] *= 0.001f; }
            InterlockedIncrement(&g_statDone);
        }
        b[12] = wx; b[13] = wy; b[14] = wz;
    }
}
void CarryStats()
{
    LONG s = InterlockedExchange(&g_statSqueezed, 0), a = InterlockedExchange(&g_statAfter, 0), d = InterlockedExchange(&g_statDone, 0);
    if (s || a) LOG("carry: arm pieces drawn into their wrists: in the world step %ld times, after the scene update %ld; bones squeezed %ld", s, a, d);
}

/* the engine's world-from-local step, just after it made a unit's world matrices (main.cpp, in jobs): an arm piece's bones but
 * the hand's to a point in its wrist, a thousandth of their size (not none: their normals must keep a length) */
void CarryAfterWorld(void* sg, void* world)
{
    LONG f = g_cutFront;
    int n = g_cutN[f];
    for (int i = 0; i < n; i++)
    {
        const ArmCut& c = g_cut[f][i];
        if ((uintptr_t)sg != c.sg || (uintptr_t)world != c.mats) continue;
        Squeeze(c, (float*)world);
        InterlockedIncrement(&g_statSqueezed);
    }
}

/* after the scene update (main.cpp), for pieces whose matrices that step did not make: the same, read from where they are */
void CarryAfterScene()
{
    LONG f = g_cutFront;
    int n = g_cutN[f];
    for (int i = 0; i < n; i++)
    {
        const ArmCut& c = g_cut[f][i];
        uintptr_t mats = 0;
        if (g_hf->read(c.sg + 0x18, &mats, 8) || mats != c.mats) continue;
        Squeeze(c, (float*)mats);
        InterlockedIncrement(&g_statAfter);
    }
}

/* ---- hiding through Lua ---- */
struct Hid { void* p; uint32_t handle; };
static Hid g_hidden[kMaxKids];
static int g_hiddenN;
static void* g_me;
static double g_nextAsk, g_nextAgain;
static volatile LONG g_answered;

static void Answered(bool ok, const char* r)
{
    static int logs;
    if (!ok || logs++ < 12) LOG("carry: the game's Lua %s: %s", ok ? "set" : "failed", r);
    InterlockedExchange(&g_answered, ok ? 1 : -1);
}

/* shown (true) or hidden; false: Lua busy */
static bool Ask(const Hid* list, const bool* visible, int n)
{
    static char code[3800];
    int k = snprintf(code, sizeof code, "local T={");
    for (int i = 0; i < n && k < (int)sizeof code - 400; i++)
        k += snprintf(code + k, sizeof code - (size_t)k, "[%llu]=%s,", (unsigned long long)list[i].handle * 4 + 1, visible[i] ? "true" : "false");
    snprintf(code + k, sizeof code - (size_t)k,
        "} local U,n,t0=stingray.Unit,0,os.clock() "
        "for _,u in ipairs(stingray.World.units(stingray.Application.main_world())) do local v=T[HD2VR_ID(u)] "
        "if v~=nil then U.set_unit_visibility(u,v) n=n+1 end end "
        "return n..' of %d units, '..math.floor((os.clock()-t0)*1000+0.5)..' ms'", n);
    return LuaRun(code, Answered);
}

void CarryFrame(int mode)
{
    double now = NowSeconds();
    void* me = g_avatar.unit ? g_eng.unitFromHandle(g_avatar.unit) : NULL;
    if (me != g_me)
    {
        g_piecesN = 0;
        g_piecesOf = NULL;
        PublishCuts(false);
        g_me = me;
        /* (what was hidden on another Helldiver, still there - a body left behind - shows again below) */
    }
    /* what hangs on him (and under that) */
    void* kids[kMaxKids];
    Kid list[kMaxKids];
    int n = 0;
    if (me)
    {
        int direct = ChildrenOf(me, kids, 32);
        for (int i = 0; i < direct && n < kMaxKids; i++)
        {
            Kid& k = list[n++];
            k = {kids[i], 0, 0, NodeOf(me, kids[i]), K_OTHER, -1, kids[i]};
            g_hf->read((uintptr_t)k.p + 8, &k.handle, 4);
            k.res = ResOf(k.handle);
            if (IsHand(k.node) && k.res && !KnownWeapon(k.res) && g_weaponsN < 24) g_weapons[g_weaponsN++] = k.res;
            k.kind = IsHand(k.node) || (k.node < 0 && k.res && k.res == g_heldResource) ? K_HAND : KnownWeapon(k.res) ? K_GUN : K_OTHER;
            for (int a = 0; a < g_piecesN; a++) if (g_pieces[a].p == k.p) { k.kind = K_ARM; k.arm = a; }
            /* its own children: a gun's sight, magazine, ... */
            void* sub[24];
            int m = ChildrenOf(k.p, sub, 24);
            for (int j = 0; j < m && n < kMaxKids; j++)
            {
                Kid& s = list[n++];
                s = {sub[j], 0, 0, -1, k.kind == K_ARM ? K_OTHER : k.kind, -1, k.p};
                g_hf->read((uintptr_t)s.p + 8, &s.handle, 4);
            }
        }
        /* the arm pieces, worked out once for this Helldiver (his arms found, a second on) */
        /* (again every 5 s, a few times, while both are not found) */
        static double since;
        static int tries;
        static void* triedOn;
        if (triedOn != me) { triedOn = me; tries = 0; since = 0; }
        if ((g_piecesOf != me || tries < 6) && g_avatar.arm[0][2] >= 0 && g_avatar.arm[1][2] >= 0)
        {
            if (since <= 0) since = now;
            if (now - since > (tries ? 5.0 : 1.0))
            {
                since = 0;
                tries++;
                g_piecesOf = me;
                g_piecesN = 0;
                int hands = 0;
                for (int i = 0; i < n && g_piecesN < 8; i++)
                {
                    if (list[i].owner != list[i].p || (list[i].kind != K_OTHER && list[i].kind != K_ARM)) continue;
                    Piece p = {};
                    p.p = list[i].p;
                    if (!HandPiece(list[i].handle, &p)) continue;
                    g_pieces[g_piecesN++] = p;
                    hands |= (p.wrist[0] >= 0 ? 1 : 0) | (p.wrist[1] >= 0 ? 2 : 0);
                    LOG("carry: a piece with his %s hand%s (%016llx): %d bones drawn into a wrist", p.wrist[0] >= 0 && p.wrist[1] >= 0 ? "left and right" : p.wrist[0] >= 0 ? "left" : "right",
                        p.wrist[0] >= 0 && p.wrist[1] >= 0 ? "s" : "", (unsigned long long)list[i].res, p.n);
                }
                if (hands != 3) LOG("carry: pieces with his hands: %s of 2 found among %d units on him", hands == 0 ? "none" : "1", n);
                else tries = 99;
            }
        }
    }
    /* what is wanted hidden: guns put away (1), all but the hands and what they hold (2) */
    bool want[kMaxKids] = {};
    for (int i = 0; i < n; i++)
    {
        const Kid& k = list[i];
        want[i] = mode >= 1 && k.handle && (k.kind == K_GUN || (mode == 2 && k.kind == K_OTHER));
    }
    PublishCuts(mode == 2 && me && g_piecesOf == me);
    /* what changes: hidden now and not wanted (or no longer on him), wanted and not hidden yet */
    Hid ask[kMaxKids];
    bool vis[kMaxKids];
    int asked = 0;
    for (int h = 0; h < g_hiddenN; h++)
    {
        bool still = false;
        for (int i = 0; i < n; i++) if (want[i] && list[i].p == g_hidden[h].p && list[i].handle == g_hidden[h].handle) still = true;
        if (!still && asked < kMaxKids && g_eng.unitFromHandle(g_hidden[h].handle) == g_hidden[h].p) { ask[asked] = g_hidden[h]; vis[asked++] = true; }
    }
    int shows = asked;
    bool again = g_hiddenN && now >= g_nextAgain;
    for (int i = 0; i < n && asked < kMaxKids; i++)
    {
        if (!want[i]) continue;
        bool known = false;
        for (int h = 0; h < g_hiddenN; h++) if (g_hidden[h].p == list[i].p && g_hidden[h].handle == list[i].handle) known = true;
        if (!known || again) { ask[asked] = {list[i].p, list[i].handle}; vis[asked++] = false; }
    }
    bool change = shows > 0 || asked > shows;
    if (!change || now < g_nextAsk) return;
    /* (said again every few seconds while anything is hidden: the game may show a piece again itself) */
    if (!Ask(ask, vis, asked)) { g_nextAsk = now + 0.1; return; }
    g_nextAsk = now + 0.25;
    g_nextAgain = now + 4;
    g_hiddenN = 0;
    for (int i = 0; i < n && g_hiddenN < kMaxKids; i++) if (want[i]) g_hidden[g_hiddenN++] = {list[i].p, list[i].handle};
    static int logs;
    if (logs++ < 20 && (shows || asked - shows > 0) && !again) LOG("carry: %d to hide, %d to show (mode %d)", asked - shows, shows, mode);
}

void CarryInstall(HfMod* mod)
{
    uintptr_t exe = (uintptr_t)GetModuleHandleW(L"helldivers2.exe");
    g_resName = hf_fn_UnitResourceName(mod);
    if (!g_resName && exe) g_resName = (HfFn_UnitResourceName)(exe + 0x1FC120); /* (as stim.cpp) */
}

/* lab: what hangs on him */
void CarryLab(const char* what, const char* arg)
{
    (void)arg;
    void* me = g_avatar.unit ? g_eng.unitFromHandle(g_avatar.unit) : NULL;
    if (!strcmp(what, "carried") && me)
    {
        void* kids[64];
        int n = ChildrenOf(me, kids, 64);
        LOG("carry: the Helldiver %08x = %p: %d children; %d hidden by us; %d arm pieces; links seen %ld", g_avatar.unit, me, n, g_hiddenN, g_piecesN, (long)g_ringN);
        for (int i = 0; i < n; i++)
        {
            uint32_t h = 0;
            uint64_t w[8] = {};
            g_hf->read((uintptr_t)kids[i] + 8, &h, 4);
            g_hf->read((uintptr_t)kids[i] + 0x1C0, w, sizeof w);
            void* sub[24];
            int m = ChildrenOf(kids[i], sub, 24);
            LOG("carry:   %p unit %08x res %016llx node %d nodes %u, %d under it; +0x1C0: %llx %llx %llx %llx %llx %llx %llx %llx", kids[i], h, (unsigned long long)ResOf(h),
                NodeOf(me, kids[i]), g_eng.nodeCount(h), m, w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7]);
        }
    }
    else if (!strcmp(what, "piece"))
    {
        unsigned h = 0;
        V3 wr[2];
        if (sscanf(arg, "%x", &h) != 1 || !BodyNodeWorld(g_avatar.arm[0][2], &wr[0], NULL) || !BodyNodeWorld(g_avatar.arm[1][2], &wr[1], NULL)) return;
        int count = (int)g_eng.nodeCount(h);
        LOG("carry: unit %08x, %d nodes; his wrists %.3f %.3f %.3f / %.3f %.3f %.3f", h, count, (double)wr[0].x, (double)wr[0].y, (double)wr[0].z, (double)wr[1].x, (double)wr[1].y, (double)wr[1].z);
        for (int i = 0; i < count && i < 80; i++)
        {
            const float* m = g_eng.worldPose(h, i);
            float w[16] = {};
            if (m) g_hf->read((uintptr_t)m, w, sizeof w);
            V3 p = {w[12], w[13], w[14]};
            LOG("carry:   %d parent %d at %.3f %.3f %.3f, %.1f / %.1f cm from the wrists", i, (int)g_eng.parent(h, i), (double)p.x, (double)p.y, (double)p.z, (double)(Len(p - wr[0]) * 100),
                (double)(Len(p - wr[1]) * 100));
        }
    }
    else if (!strcmp(what, "luaid"))
    {
        /* the Lua value of his unit, and what it holds, beside his pointer and handle */
        char code[400];
        snprintf(code, sizeof code, "for _,u in ipairs(stingray.World.units(stingray.Application.main_world())) do if tostring(u)==\"[Unit '#ID[%016llx]']\" then "
            "return string.format('%%.0f', HD2VR_ID(u)) end end return 'none'", (unsigned long long)ResOf(g_avatar.unit));
        LOG("carry: his unit %p, handle %u (%08x)", me, g_avatar.unit, g_avatar.unit);
        LuaRun(code, [](bool ok, const char* r) { LOG("carry: Lua %s: his value holds %s", ok ? "says" : "failed", r); });
    }
}
