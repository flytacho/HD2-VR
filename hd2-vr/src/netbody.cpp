/* Your VR body as your teammates see it (0.44): co-op through HellForge's mod channel.
 *
 * Each machine's game draws the other players as its own animation has them: a VR player's arms, wherever their hands really are, are
 * the game's idle aim there. So twenty times a second this machine tells every other one in the lobby (the mod channel: the same mod
 * there, in order, reliably) how its Helldiver's torso and arms lie - each bone's turn against its parent, as the body pass made it -
 * and draws what the others tell it on their Helldivers: the same turns, put in at their units' world step as the local Helldiver's
 * own are (body.cpp's overrides), eased over a tenth of a second. Only turns travel, never places or sizes, so a bone's length is the
 * one each machine has; and a Helldiver is drawn so only while the same skeleton is there (its count of nodes and its two hands'
 * attach nodes agree), and only while messages come: half a second without one and the game's animation has him again.
 *
 * Nothing is sent in solo, and a machine without the mod simply sees the game's animation. Lab: `netloop <seconds>` hands this
 * machine's own messages back to itself that late, on its own Helldiver - the arms then follow the hands that much later. What is
 * sent is the turns the body pass made, copied from the local poses right after it (before the scene update). */
#include "common.h"

enum { NET_MAGIC = 0x5652, NET_VERSION = 1, NET_BONES = 24, NET_PEERS = 8 };
#pragma pack(push, 1)
struct NetBone { uint16_t node; int16_t q[4]; };
struct NetPose
{
    uint16_t magic, version;
    uint16_t seq;
    uint16_t nodes, attachL, attachR;  /* the skeleton they are for: its count of nodes, the two hands' attach nodes */
    uint8_t count, flags;
    NetBone bone[NET_BONES];
};
#pragma pack(pop)

static Q Unpack(const int16_t* q) { return QNorm({q[0] / 32767.0f, q[1] / 32767.0f, q[2] / 32767.0f, q[3] / 32767.0f}); }
static void Pack(Q q, int16_t* out)
{
    q = QNorm(q);
    if (q.w < 0) q = {-q.x, -q.y, -q.z, -q.w};
    const float v[4] = {q.x, q.y, q.z, q.w};
    for (int i = 0; i < 4; i++) out[i] = (int16_t)lroundf(Clampf(v[i], -1, 1) * 32767.0f);
}
/* a local pose's rotation (its first nine floats: the child's axes in its parent's frame, as rows) and back */
static Q FromRows(const float* v) { return QFromAxes({v[0], v[1], v[2]}, {v[3], v[4], v[5]}, {v[6], v[7], v[8]}); }
static void ToRows(Q q, float* v)
{
    V3 a = QRot(q, {1, 0, 0}), b = QRot(q, {0, 1, 0}), c = QRot(q, {0, 0, 1});
    v[0] = a.x; v[1] = a.y; v[2] = a.z; v[3] = b.x; v[4] = b.y; v[5] = b.z; v[6] = c.x; v[7] = c.y; v[8] = c.z;
}
static Q Slerp(Q a, Q b, float t)
{
    float d = a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w;
    if (d < 0) { b = {-b.x, -b.y, -b.z, -b.w}; d = -d; }
    if (d > 0.9995f) return QNorm({a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t});
    float th = acosf(d), s = sinf(th), wa = sinf((1 - t) * th) / s, wb = sinf(t * th) / s;
    return {a.x * wa + b.x * wb, a.y * wa + b.y * wb, a.z * wa + b.z * wb, a.w * wa + b.w * wb};
}

/* ---- the others ---- */

struct Peer
{
    uint64_t peer = 0;
    uint32_t entity = 0;
    double lastAt = -10;              /* the last message */
    NetPose pose{};                   /* ... it */
    Q now[NET_BONES];                 /* what is drawn, eased towards it */
    bool eased = false;
    uint32_t unit = 0;
    bool fits = false;                /* its skeleton is the one the message is for */
    double toldAt = -100;
};
static Peer g_peers[NET_PEERS];
static double g_lastPass = -1;

/* the overrides of the others' Helldivers, by unit: written in at their world step (BodyApplyOverrides) - two copies by turns */
struct Set { uintptr_t sg = 0, local = 0; int n = 0; uint16_t node[NET_BONES]; float v[NET_BONES][9]; };
static Set g_sets[2][NET_PEERS];
static volatile LONG g_setFront, g_setCount, g_applied;

/* this Helldiver's bones as the body pass turned them last (CopyOwn, below) */
static int g_ownNodes[NET_BONES], g_ownCount, g_ownAttach[2];
static float g_own[NET_BONES][9];
static double g_ownAt = -10;

/* lab: this machine's own messages, back to itself that late */
static double g_loop;
static float g_loopTurn;  /* (lab: the replayed left upper arm turned this much more, degrees: the drawn arm must follow it) */
struct Held { double at; NetPose pose; };
static Held g_loopRing[64];
static uint32_t g_loopIn, g_loopOut;
/* lab: each bone told of, as the pass has it now and as the unit's local pose holds it */
void NetBodyLabDump()
{
    int nodes[NET_BONES], attach[2], count = BodySyncNodes(nodes, NET_BONES, attach);
    LOG("lab: net body: %d bones, attach %d %d, the pass's list %s", count, attach[0], attach[1], count ? "" : "(none)");
    for (int i = 0; i < count; i++)
    {
        float v[9] = {}, w[9] = {};
        bool pass = false;
        for (int j = 0; j < g_ownCount; j++) if (g_ownNodes[j] == nodes[i]) { memcpy(v, g_own[j], sizeof v); pass = true; }
        const float* lp = g_eng.localPose(g_avatar.unit, nodes[i]);
        bool unit = lp && !g_hf->read((uintptr_t)lp, w, sizeof w);
        Q q = FromRows(pass ? v : w);
        LOG("lab: net body: node %d: pass %s %.3f %.3f %.3f | unit %s %.3f %.3f %.3f | q %.3f %.3f %.3f %.3f", nodes[i], pass ? "yes" : "no", (double)v[0], (double)v[1], (double)v[2],
            unit ? "yes" : "no", (double)w[0], (double)w[1], (double)w[2], (double)q.x, (double)q.y, (double)q.z, (double)q.w);
    }
}
void NetBodyLabLoop(float seconds, float turn)
{
    g_loop = seconds;
    g_loopTurn = turn;
    g_loopIn = g_loopOut = 0;
    LOG("lab: the body's messages %s", seconds > 0 ? "handed back to this machine, on its own Helldiver" : "to the lobby only");
    if (seconds <= 0) InterlockedExchange(&g_setCount, 0);
}

static Peer* PeerOf(uint64_t peer, bool make)
{
    Peer* empty = NULL;
    for (auto& p : g_peers)
    {
        if (p.peer == peer && (p.peer || p.entity)) return &p;
        if (!p.peer && !p.entity && !empty) empty = &p;
    }
    if (!make) return NULL;
    if (!empty)
    {
        empty = &g_peers[0];
        for (auto& p : g_peers) if (p.lastAt < empty->lastAt) empty = &p;
    }
    *empty = Peer();
    empty->peer = peer;
    return empty;
}

void NetBodyPlayer(uint64_t peer, uint32_t entity, bool local)
{
    if (local) return;
    Peer* p = PeerOf(peer, true);
    if (p->entity != entity) { p->entity = entity; p->unit = 0; p->fits = false; }
    LOG("net body: player %llx on the ground (entity %08x)", (unsigned long long)peer, entity);
}

static void Received(uint64_t from, const void* data, uint32_t bytes)
{
    const NetPose* m = (const NetPose*)data;
    size_t head = offsetof(NetPose, bone);
    if (bytes < head || m->magic != NET_MAGIC || m->version != NET_VERSION || m->count > NET_BONES || bytes < head + m->count * sizeof(NetBone)) return;
    Peer* p = PeerOf(from, true);
    memset(&p->pose, 0, sizeof p->pose);
    memcpy(&p->pose, data, head + m->count * sizeof(NetBone));
    if (p->lastAt < NowSeconds() - 1) p->eased = false;
    p->lastAt = NowSeconds();
}

static void OnMessage(HfMod* mod, const HfEventInfo* e, void* user)
{
    (void)mod; (void)user;
    const HfMessageEvent* m = (const HfMessageEvent*)e;
    if (m->bytes <= HF_MESSAGE_MAX) Received(m->from, m->data, m->bytes);
}

void NetBodyInit()
{
    if (g_hf->size < offsetof(HfApi, send) + sizeof(void*)) { LOG("net body: this HellForge has no mod channel: teammates see the game's animation"); return; }
    if (hf_subscribe_(g_mod, HF_ON_MESSAGE, HF_LISTENER_(OnMessage), NULL, 0) == 0) LOG("net body: listening to the other machines of a lobby (their VR bodies)");
}

static bool Fits(uint32_t unit, const NetPose& m)
{
    if (!unit || !g_eng.nodeCount || !g_eng.hasNode || !g_eng.node || (int)g_eng.nodeCount(unit) != m.nodes) return false;
    uint32_t l = IdString32("attach_hand_l"), r = IdString32("attach_hand_r");
    return (g_eng.hasNode(unit, l) & 0xFF) && (g_eng.hasNode(unit, r) & 0xFF) && g_eng.node(unit, l) == m.attachL && g_eng.node(unit, r) == m.attachR;
}
static uintptr_t SceneGraphOf(uintptr_t unit)
{
    uintptr_t table = 0, graph = 0;
    if (!unit || g_hf->read(unit, &table, 8) || g_hf->read(table + 0xE8, &graph, 8) || !graph) return 0;
    uintptr_t sg = ((uintptr_t(*)(uintptr_t))graph)(unit);
    return sg ? sg + 0x10 : 0;
}

/* this Helldiver's bones as the body pass has just turned them (its local poses before the scene update: nothing else has been put
 * over them yet - in the lab's loop the replayed turns come later, at the world step) */
static void CopyOwn(double now)
{
    if (now - g_bodyPassAt > 0.02 || !g_avatar.unit) return;
    int count = BodySyncNodes(g_ownNodes, NET_BONES, g_ownAttach), n = 0;
    for (int i = 0; i < count; i++)
    {
        const float* lp = g_eng.localPose(g_avatar.unit, g_ownNodes[i]);
        if (!lp || g_hf->read((uintptr_t)lp, g_own[n], sizeof g_own[n])) continue;
        g_ownNodes[n++] = g_ownNodes[i];
    }
    g_ownCount = n;
    g_ownAt = now;
}

/* before the main world's scene update (main.cpp, after the body pass): each other Helldiver's bones, eased, ready for its world step */
void NetBodyPass()
{
    double now = NowSeconds(), dt = g_lastPass > 0 ? Clampf((float)(now - g_lastPass), 0, 0.2f) : 0;
    g_lastPass = now;
    CopyOwn(now);
    while (g_loop > 0 && g_loopOut != g_loopIn && now - g_loopRing[g_loopOut % 64].at >= g_loop)
    {
        NetPose m = g_loopRing[g_loopOut++ % 64].pose;
        if (g_loopTurn != 0 && m.count >= 6)
        {
            NetBone& b = m.bone[m.count - 6]; /* (the left upper arm: the left arm's three come before the right arm's) */
            Pack(QMul(Unpack(b.q), QAxisAngle({0, 0, 1}, g_loopTurn * kDeg)), b.q);
        }
        Received(1, &m, sizeof m);
        if (Peer* p = PeerOf(1, false)) p->entity = BodyAvatarEntity();
    }
    float k = 1 - expf(-(float)dt / 0.1f);
    LONG back = 1 - g_setFront;
    int n = 0;
    for (auto& p : g_peers)
    {
        if (!p.entity || now - p.lastAt > 0.5 || !p.pose.count) continue;
        if (!p.unit || (g_eng.alive && !(g_eng.alive(p.unit) & 0xFF))) { p.unit = WeaponsUnitOf(p.entity); p.fits = false; }
        if (!p.unit) continue;
        if (!p.fits)
        {
            p.fits = Fits(p.unit, p.pose);
            if (now - p.toldAt > 30)
            {
                p.toldAt = now;
                LOG("net body: player %llx's Helldiver (unit %08x) %s", (unsigned long long)p.peer, p.unit, p.fits ? "drawn as their VR body" :
                    "has another skeleton than their messages: the game's animation");
            }
            if (!p.fits) continue;
        }
        uintptr_t u = (uintptr_t)g_eng.unitFromHandle(p.unit), sgb = u ? SceneGraphOf(u) : 0, local = 0;
        if (!sgb || g_hf->read(sgb + 0x10, &local, 8) || !local) continue;
        Set& s = g_sets[back][n];
        s.sg = sgb;
        s.local = local;
        s.n = 0;
        for (int i = 0; i < p.pose.count && i < NET_BONES; i++)
        {
            Q want = Unpack(p.pose.bone[i].q);
            p.now[i] = p.eased ? Slerp(p.now[i], want, k) : want;
            s.node[s.n] = p.pose.bone[i].node;
            ToRows(p.now[i], s.v[s.n]);
            s.n++;
        }
        p.eased = true;
        n++;
    }
    InterlockedExchange(&g_setFront, back);
    InterlockedExchange(&g_setCount, n);
    static double labAt;
    if (g_loop > 0 && now - labAt > 2)
    {
        labAt = now;
        /* (lab: each bone told against the same bone as the pass turned it now: the most apart, and which) */
        const Peer& p = g_peers[0];
        float most = -1;
        int which = -1;
        for (int i = 0; i < p.pose.count; i++)
        {
            int k = -1;
            for (int j = 0; j < g_ownCount; j++) if (g_ownNodes[j] == p.pose.bone[i].node) k = j;
            if (k < 0) continue;
            Q a = FromRows(g_own[k]), c = Unpack(p.pose.bone[i].q);
            float d = fabsf(a.x * c.x + a.y * c.y + a.z * c.z + a.w * c.w), deg = 2 * acosf(Clampf(d, 0, 1)) / kDeg;
            if (deg > most) { most = deg; which = p.pose.bone[i].node; }
        }
        LOG("lab: net body: %d Helldiver(s) set, %ld written at their world step in 2 s; of %d bones told, node %d the most apart from the pass's own now: %.1f deg (message %u)",
            n, InterlockedExchange(&g_applied, 0), p.pose.count, which, (double)most, p.pose.seq);
    }
}

/* at a unit's world step (main.cpp's hook, through BodyApplyOverrides): the others' bones turned as they are */
void NetBodyApply(void* sg, void* local)
{
    LONG n = g_setCount, f = g_setFront;
    for (int i = 0; i < n; i++)
    {
        const Set& s = g_sets[f][i];
        if ((uintptr_t)sg != s.sg || (uintptr_t)local != s.local) continue;
        for (int b = 0; b < s.n; b++) memcpy((uint8_t*)local + (size_t)s.node[b] * 0x40, s.v[b], sizeof s.v[b]);
        InterlockedIncrement(&g_applied);
        return;
    }
}

/* ---- this machine's (Tick, the game thread): twenty times a second, in a mission, while the body pass drives the body ---- */
void NetBodySend(bool driving)
{
    static double next;
    double now = NowSeconds();
    if (now < next) return;
    next = now + 0.05;
    if (!driving || g_hf->size < offsetof(HfApi, send) + sizeof(void*) || !g_avatar.unit) return;
    HfSession session = {};
    g_hf->session(g_mod, &session);
    if (session.role == HF_SESSION_SOLO && g_loop <= 0) return;
    if (now - g_ownAt > 0.15 || g_ownCount <= 0 || !g_eng.nodeCount) return;
    static NetPose m;
    static uint16_t seq;
    m.magic = NET_MAGIC;
    m.version = NET_VERSION;
    m.seq = seq++;
    m.nodes = (uint16_t)g_eng.nodeCount(g_avatar.unit);
    m.attachL = (uint16_t)g_ownAttach[0];
    m.attachR = (uint16_t)g_ownAttach[1];
    m.flags = 0;
    m.count = 0;
    for (int i = 0; i < g_ownCount; i++)
    {
        m.bone[m.count].node = (uint16_t)g_ownNodes[i];
        Pack(FromRows(g_own[i]), m.bone[m.count].q);
        m.count++;
    }
    uint32_t bytes = (uint32_t)(offsetof(NetPose, bone) + m.count * sizeof(NetBone));
    if (g_loop > 0)
    {
        /* (lab: how far each bone turned since the last message, the most in 2 s) */
        static NetPose was;
        static float moved;
        static double toldMoved;
        for (int i = 0; i < m.count && i < was.count; i++)
        {
            Q a = Unpack(m.bone[i].q), c = Unpack(was.bone[i].q);
            float d = fabsf(a.x * c.x + a.y * c.y + a.z * c.z + a.w * c.w), deg = 2 * acosf(Clampf(d, 0, 1)) / kDeg;
            if (deg > moved) moved = deg;
        }
        was = m;
        if (now - toldMoved > 2) { toldMoved = now; LOG("lab: net body: sent %u bones; the most a bone turned between two messages: %.1f deg", m.count, (double)moved); moved = 0; }
    }
    if (g_loop > 0 && g_loopIn - g_loopOut < 64) g_loopRing[g_loopIn++ % 64] = {now, m};
    static uint32_t sent, refused;
    static double toldAt;
    if (session.role != HF_SESSION_SOLO) { if (g_hf->send(g_mod, HF_TO_ALL, &m, bytes) == 0) sent++; else refused++; }
    if (now - toldAt > 60 && (sent || refused))
    {
        toldAt = now;
        LOG("net body: %u messages of %u bytes sent to the lobby (%u bones), %u refused", sent, bytes, m.count, refused);
        sent = refused = 0;
    }
}
