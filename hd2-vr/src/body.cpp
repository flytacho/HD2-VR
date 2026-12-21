/* The local Helldiver's body: its unit, its skeleton, arm IK to the controllers, and hiding the head in first person.
 *
 * Finding the unit: the avatar entity comes from HF_ON_WEAPON (or the first simulated avatar in AvatarManager); the
 * HealthManager descriptors name each entity's unit handle (+8 entity, +12 unit).
 *
 * Finding the arms: bone names are not documented, but the wield node is (attach_hand_r). Its parent is the hand; up
 * the parents, the first joint 17-50 cm from the wrist is the elbow, and the next one 17-50 cm further the shoulder.
 * The whole skeleton is written to the log once (index, parent, position) so the mapping can be checked.
 *
 * Poses: world poses are 4x4 rows (right, forward, up, position); local poses 3x3 rows, position, scale. A bone's
 * local rotation for a wanted world rotation W: L = W * P^T (P its parent's world rotation, rows normalised). */
#include "common.h"

Avatar g_avatar;
static float g_ikError[2], g_ikReach[2];
static V3 g_wristPos[2];          /* each wrist's world pose after this frame's IK (for the left-hand item) */
static M3 g_wristRot[2];
static bool g_wristSolved[2];
static int g_ikCount[2];
static bool g_attachMoved[2];     /* the wield node was moved by an override last frame (the item to the left hand) */
static bool g_clavMoved[2];       /* the collar bone turned this frame (a hand beyond the arm's reach) */
static M3 g_lies[2];              /* each hand on its forearm, the arm hanging: the standing pose's */
static bool g_liesKnown;
static bool g_torsoDone, g_fingersDone; /* this frame's upper body under the head, the fingers set (below) */
static uint32_t g_wantEntity;
static ULONGLONG g_nextSearch;
static bool g_dumped;

void BodySetAvatarEntity(uint32_t entity)
{
    if (entity == 0 || entity == g_wantEntity) return;
    g_wantEntity = entity;
    g_avatar = Avatar();
    g_nextSearch = 0;
    LOG("body: local Helldiver entity %08x", entity);
}

/* The first avatar simulated here (solo: the local Helldiver). */
static uint32_t FirstAvatar()
{
    HfAvatarManager* am = hf_global_AvatarManager(g_mod);
    uint32_t simulated = 0;
    uintptr_t desc = 0;
    uint32_t entity = 0;
    if (!am || g_hf->read((uintptr_t)am + 0x70, &simulated, 4) || simulated == 0 ||
        g_hf->read((uintptr_t)am + 0x110, &desc, 8) || desc == 0 || g_hf->read(desc + 8, &entity, 4)) return 0;
    return entity;
}

static uint32_t UnitOfEntity(uint32_t entity)
{
    HfHealthManager* hm = hf_global_HealthManager(g_mod);
    if (!hm) return 0;
    uint32_t count = 0;
    uintptr_t descriptors = 0;
    if (g_hf->read((uintptr_t)hm + 0x1020, &count, 4) || g_hf->read((uintptr_t)hm + 0x1048, &descriptors, 8) || !descriptors || count > 65536) return 0;
    for (uint32_t i = 0; i < count; i++)
    {
        uintptr_t d = 0;
        uint32_t e = 0, unit = 0;
        if (g_hf->read(descriptors + 8 * (uintptr_t)i, &d, 8) || !d || g_hf->read(d + 8, &e, 4)) continue;
        if (e == entity && !g_hf->read(d + 12, &unit, 4)) return unit;
    }
    return 0;
}

static bool HasNode(const char* name, int* node)
{
    uint32_t id = IdString32(name);
    if ((g_eng.hasNode(g_avatar.unit, id) & 0xFF) == 0) return false;
    *node = (int)g_eng.node(g_avatar.unit, id);
    return true;
}

/* A node's parent. Seen in the game (0.3 log): the call returns the parent's index itself, -1 for the root (node 1's
 * parent is 0, the root returns 0xFFFFFFFF) - not the packed form the SDK describes, which made every bone look like a
 * child of the root. */
static int g_nodeCount;
static int Parent(int node)
{
    uint32_t p = g_eng.parent(g_avatar.unit, node);
    if (p == 0xFFFFFFFFu) return -1;
    if ((int)p >= 0 && (int)p < g_nodeCount && (int)p != node) return (int)p;
    return -1;
}

/* The unit still exists. 0.5 crashed entering a mission: the ship's Helldiver unit was destroyed and the body pass kept
 * calling the engine with its handle (UnitWorldPose read through a null unit). Every engine call on the body checks
 * this first; a gone unit is forgotten, so the next BodyRefresh finds the new one. */
static bool Alive()
{
    if (!g_avatar.unit) return false;
    bool alive = g_eng.alive ? (g_eng.alive(g_avatar.unit) & 0xFF) != 0 : g_eng.unitFromHandle(g_avatar.unit) != NULL;
    if (alive && !g_eng.unitFromHandle(g_avatar.unit)) alive = false;
    if (!alive)
    {
        LOG("body: unit %08x is gone; looking for the Helldiver again", g_avatar.unit);
        uint32_t entity = g_avatar.entity;
        g_avatar = Avatar();
        g_avatar.entity = entity;
    }
    return alive;
}

int BodyNodeCount() { return g_nodeCount; }
/* node is below (or is) top in his skeleton */
bool BodyNodeUnder(int node, int top)
{
    for (int p = node, guard = 0; p >= 0 && guard < 128; p = Parent(p), guard++) if (p == top) return true;
    return false;
}

bool BodyNodeWorld(int node, V3* position, M3* rotation)
{
    if (!g_avatar.unit || node < 0 || node >= g_nodeCount || !Alive()) return false;
    const float* m = g_eng.worldPose(g_avatar.unit, node);
    if (!m) return false;
    float w[16];
    if (g_hf->read((uintptr_t)m, w, sizeof w)) return false;
    if (position) *position = {w[12], w[13], w[14]};
    if (rotation) *rotation = MNormRows({{{w[0], w[1], w[2]}, {w[4], w[5], w[6]}, {w[8], w[9], w[10]}}});
    return true;
}

static void* UnitPtr() { return g_eng.unitFromHandle(g_avatar.unit); }

/* Sets a node's rotation so its world rotation becomes `want`, keeping its local position and scale. */
static bool SetWorldRotation(int node, const M3& want)
{
    if (!Alive()) return false;
    int parent = Parent(node);
    M3 parentRot = {{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
    if (parent >= 0 && !BodyNodeWorld(parent, NULL, &parentRot)) return false;
    const float* lp = g_eng.localPose(g_avatar.unit, node);
    float pose[16];
    if (!lp || g_hf->read((uintptr_t)lp, pose, sizeof pose)) return false;
    M3 local = MNormRows(MMul(want, MT(parentRot)));
    for (int r = 0; r < 3; r++) { pose[r * 3 + 0] = local.r[r].x; pose[r * 3 + 1] = local.r[r].y; pose[r * 3 + 2] = local.r[r].z; }
    g_eng.setLocalPose(g_avatar.unit, node, pose);
    void* world = g_eng.mainWorld();
    void* unit = UnitPtr();
    if (world && unit) g_eng.updateUnit(world, unit);
    return true;
}

static void DumpSkeleton(int count)
{
    V3 rootPos;
    M3 rootRot;
    if (!BodyNodeWorld(0, &rootPos, &rootRot)) return;
    LOG("body: skeleton of %d nodes (index:parent (x right, y forward, z up) cm from the root):", count);
    char line[512];
    int used = 0;
    for (int i = 0; i < count; i++)
    {
        V3 p;
        if (!BodyNodeWorld(i, &p, NULL)) continue;
        V3 d = p - rootPos;
        V3 l = {Dot(d, rootRot.r[0]), Dot(d, rootRot.r[1]), Dot(d, rootRot.r[2])};
        used += snprintf(line + used, sizeof line - used, " %d:%d(%.0f,%.0f,%.0f)", i, Parent(i), l.x * 100, l.y * 100, l.z * 100);
        if (used > 400 || i == count - 1) { LOG("body:%s", line); used = 0; line[0] = 0; }
    }
    static const char* probes[] = {"head", "neck", "spine1", "spine2", "attach_hand_r", "attach_hand_l"};
    used = 0;
    line[0] = 0;
    for (const char* name : probes)
    {
        int node;
        if (HasNode(name, &node)) used += snprintf(line + used, sizeof line - used, " %s=%d", name, node);
        if (used > 400) { LOG("body: named nodes:%s", line); used = 0; line[0] = 0; }
    }
    LOG("body: named nodes:%s", used ? line : " (none of the probed names)");
}

/* From an attach node up to the shoulder; false when the chain does not look like an arm. The wrist is the attach
 * node's parent (the hand); the elbow the first joint 17-50 cm up from it; the shoulder, among the next four joints,
 * the one whose distance from the elbow is nearest the forearm's length (so an upper-arm twist joint halfway up, or the
 * collar bone, is not taken). */
static bool FindArm(int attach, int out[4], const char* side)
{
    int chain[24], n = 0;
    for (int p = Parent(attach); p >= 0 && n < 24; p = Parent(p)) chain[n++] = p;
    char path[256];
    int used = 0;
    for (int i = 0; i < n && used < 230; i++) used += snprintf(path + used, sizeof path - used, "%s%d", i ? "<" : "", chain[i]);
    LOG("body: %s attach %d, up the parents: %s", side, attach, n ? path : "(none)");
    if (n < 3) return false;
    V3 pos[24];
    for (int i = 0; i < n; i++) if (!BodyNodeWorld(chain[i], &pos[i], NULL)) return false;
    int wrist = 0, elbow = -1, shoulder = -1;
    for (int i = 1; i < n && elbow < 0; i++)
    {
        float d = Len(pos[i] - pos[wrist]);
        if (d >= 0.17f && d <= 0.5f) elbow = i;
    }
    /* The shoulder: the elbow's first ancestor 15-50 cm from it - the upper arm bone itself, whose length is the same in
     * any pose. 0.9 took the joint whose distance came nearest the forearm's length, which depends on the pose: three
     * of the user's five drops took the chest (node 28) for the left shoulder, and the arm solver then turned the whole
     * upper body. */
    if (elbow >= 0)
        for (int i = elbow + 1; i < n && i <= elbow + 3 && shoulder < 0; i++)
        {
            float d = Len(pos[i] - pos[elbow]);
            if (d >= 0.15f && d <= 0.5f) shoulder = i;
        }
    if (elbow < 0 || shoulder < 0) { LOG("body: %s arm not found from its attach node (%d ancestors)", side, n); return false; }
    out[0] = chain[shoulder]; out[1] = chain[elbow]; out[2] = chain[wrist]; out[3] = attach;
    LOG("body: %s arm shoulder %d, elbow %d, wrist %d, attach %d (upper %.0f cm, forearm %.0f cm)", side, out[0], out[1], out[2], out[3],
        Len(pos[elbow] - pos[shoulder]) * 100, Len(pos[wrist] - pos[elbow]) * 100);
    return true;
}

/* ---- the torso and the right hand's fingers (found with the arms) ---- */
enum { T_SPINE1, T_SPINE2, T_CHEST, T_CLAV_L, T_CLAV_R, T_NECK, T_HEAD, T_COUNT };
static int g_torso[T_COUNT];
static bool g_torsoFound;
static M3 g_torsoRest[T_COUNT];   /* each node's world rotation against the root's, standing idle (the ship) */
static V3 g_headRest;              /* the head bone from the root, in the root's frame, standing idle */
static bool g_restOk;
static int g_restNodes;            /* the skeleton the rest was taken on (its node count) */
/* fingers of the right hand: [finger][joint], finger 0 thumb, 1 index, 2 middle, 3 ring, 4 pinky; joint 0 the base */
static int g_finger[5][3];
static bool g_fingersFound;
static int g_mappedNodes, g_mappedArm[2][4]; /* the arm mapping of the first skeleton, for the same rig later */

static void FindTorso()
{
    g_torsoFound = false;
    for (int& t : g_torso) t = -1;
    int s1, s2, neck;
    if (!HasNode("spine1", &s1) || !HasNode("spine2", &s2) || !HasNode("neck", &neck) || g_avatar.head < 0) return;
    int cl = Parent(g_avatar.arm[0][0]), cr = Parent(g_avatar.arm[1][0]);
    int chest = cl >= 0 ? Parent(cl) : -1;
    if (cl < 0 || cr < 0 || chest < 0 || Parent(cr) != chest || Parent(chest) != s2 || Parent(s2) != s1 || Parent(neck) != chest ||
        Parent(g_avatar.head) != neck)
    { LOG("body: the torso chain is not the expected one (spine1 %d spine2 %d chest %d neck %d); the torso follows the animation", s1, s2, chest, neck); return; }
    int t[T_COUNT] = {s1, s2, chest, cl, cr, neck, g_avatar.head};
    memcpy(g_torso, t, sizeof t);
    g_torsoFound = true;
    LOG("body: torso spine1 %d, spine2 %d, chest %d, collar bones %d %d, neck %d, head %d", s1, s2, chest, cl, cr, neck, g_avatar.head);
}

/* The right hand's five fingers: the hand's children with a chain of joints (not the wield node). The thumb's base is
 * the nearest the wrist; of the other four, the two ends of the row are the index and the pinky, and the index is the
 * end nearer the thumb. */
static void FindFingers()
{
    g_fingersFound = false;
    int hand = g_avatar.arm[1][2], attach = g_avatar.arm[1][3];
    if (hand < 0) return;
    int bases[8], nb = 0;
    for (int i = 0; i < g_nodeCount && nb < 8; i++)
        if (Parent(i) == hand && i != attach) bases[nb++] = i;
    if (nb != 5) { LOG("body: the right hand has %d finger chains (not 5); no pointing finger", nb); return; }
    int chain[5][3];
    V3 base[5], wrist;
    if (!BodyNodeWorld(hand, &wrist, NULL)) return;
    for (int f = 0; f < 5; f++)
    {
        chain[f][0] = bases[f];
        chain[f][1] = chain[f][2] = -1;
        for (int i = 0; i < g_nodeCount; i++) if (Parent(i) == chain[f][0]) { chain[f][1] = i; break; }
        for (int i = 0; chain[f][1] >= 0 && i < g_nodeCount; i++) if (Parent(i) == chain[f][1]) { chain[f][2] = i; break; }
        if (chain[f][2] < 0 || !BodyNodeWorld(bases[f], &base[f], NULL)) { LOG("body: finger chain %d is short; no pointing finger", bases[f]); return; }
    }
    int thumb = 0;
    for (int f = 1; f < 5; f++) if (Len(base[f] - wrist) < Len(base[thumb] - wrist)) thumb = f;
    int rest[4], nr = 0;
    for (int f = 0; f < 5; f++) if (f != thumb) rest[nr++] = f;
    int e0 = rest[0], e1 = rest[1];
    for (int i = 0; i < 4; i++)
        for (int j = i + 1; j < 4; j++)
            if (Len(base[rest[i]] - base[rest[j]]) > Len(base[e0] - base[e1])) { e0 = rest[i]; e1 = rest[j]; }
    int index = Len(base[e0] - base[thumb]) < Len(base[e1] - base[thumb]) ? e0 : e1, pinky = index == e0 ? e1 : e0;
    /* the middle two by their distance from the index */
    int mid[2], nm = 0;
    for (int f : rest) if (f != index && f != pinky) mid[nm++] = f;
    if (Len(base[mid[0]] - base[index]) > Len(base[mid[1]] - base[index])) { int s = mid[0]; mid[0] = mid[1]; mid[1] = s; }
    const int order[5] = {thumb, index, mid[0], mid[1], pinky};
    for (int f = 0; f < 5; f++) for (int j = 0; j < 3; j++) g_finger[f][j] = chain[order[f]][j];
    g_fingersFound = true;
    LOG("body: right hand fingers: thumb %d, index %d, middle %d, ring %d, pinky %d", g_finger[0][0], g_finger[1][0], g_finger[2][0],
        g_finger[3][0], g_finger[4][0]);
}

static void FindSkeleton()
{
    int count = (int)g_eng.nodeCount(g_avatar.unit);
    g_nodeCount = count;
    if (count < 5 || count > 2000) { LOG("body: the unit has %d nodes; no skeleton", count); return; }
    if (!g_dumped) { DumpSkeleton(count); g_dumped = true; }
    int attach;
    if (g_mappedNodes == count)
    {
        /* the same rig as before: its arms as first found (a hellpod or a dive pose can fool the search) */
        memcpy(g_avatar.arm, g_mappedArm, sizeof g_mappedArm);
        g_avatar.skeleton = true;
        LOG("body: arms as on the first Helldiver: shoulders %d %d, elbows %d %d, wrists %d %d", g_avatar.arm[0][0], g_avatar.arm[1][0],
            g_avatar.arm[0][1], g_avatar.arm[1][1], g_avatar.arm[0][2], g_avatar.arm[1][2]);
    }
    else
    {
        bool r = HasNode("attach_hand_r", &attach) && FindArm(attach, g_avatar.arm[1], "right");
        bool l = HasNode("attach_hand_l", &attach) && FindArm(attach, g_avatar.arm[0], "left");
        if (r || l) g_avatar.skeleton = true;
        /* kept only when each shoulder is its elbow's own parent (the upper arm bone) */
        if (r && l && Parent(g_avatar.arm[0][1]) == g_avatar.arm[0][0] && Parent(g_avatar.arm[1][1]) == g_avatar.arm[1][0])
        { g_mappedNodes = count; memcpy(g_mappedArm, g_avatar.arm, sizeof g_mappedArm); }
    }
    static const char* heads[] = {"head", "Head", "j_head", "attach_head", "attach_helmet"};
    for (const char* name : heads)
        if (HasNode(name, &g_avatar.head)) { LOG("body: head node \"%s\" = %d", name, g_avatar.head); break; }
    if (g_avatar.skeleton && g_avatar.arm[0][0] >= 0 && g_avatar.arm[1][0] >= 0) { FindTorso(); FindFingers(); }
    if (g_restNodes && g_restNodes != count) g_restOk = false;
    if (g_avatar.head < 0)
    {
        /* The highest node (the Helldiver stands when it spawns). */
        float best = -1e9f;
        for (int i = 0; i < count; i++)
        {
            V3 p;
            if (BodyNodeWorld(i, &p, NULL) && p.z > best) { best = p.z; g_avatar.head = i; }
        }
        LOG("body: head taken as the highest node, %d", g_avatar.head);
    }
}

/* The unit with a wield node (attach_hand_r) whose root is nearest the game camera, within 6 m: the Helldiver the
 * third-person camera follows. Used when the entity lookup finds nothing. */
static uint32_t UnitNearCamera(uintptr_t world, V3 cameraPos)
{
    uint32_t count = 0;
    uintptr_t units = 0;
    if (!world || g_hf->read(world + WORLD_UNITS, &count, 4) || g_hf->read(world + WORLD_UNITS + 8, &units, 8) || !units || count > 100000) return 0;
    const uint32_t hand = IdString32("attach_hand_r");
    uint32_t best = 0;
    float bestD = 6.0f;
    for (uint32_t i = 0; i < count; i++)
    {
        uintptr_t unit = 0;
        uint32_t ref = 0;
        if (g_hf->read(units + 8 * (uintptr_t)i, &unit, 8) || !unit || g_hf->read(unit + 8, &ref, 4) || !ref) continue;
        const float* m = g_eng.worldPose(ref, 0);
        float w[16];
        if (!m || g_hf->read((uintptr_t)m, w, sizeof w)) continue;
        float d = Len(V3{w[12], w[13], w[14]} - cameraPos);
        if (d >= bestD || (g_eng.hasNode(ref, hand) & 0xFF) == 0) continue;
        if (g_eng.nodeCount(ref) < 20) continue; /* a weapon has the joint too; a body has many nodes */
        best = ref;
        bestD = d;
    }
    return best;
}

bool BodyRefresh(uintptr_t world, V3 cameraPos)
{
    if (!g_eng.worldPose || !g_eng.localPose || !g_eng.node || !g_eng.hasNode || !g_eng.parent || !g_eng.nodeCount) return false;
    if (g_avatar.unit && Alive()) return true;
    ULONGLONG now = GetTickCount64();
    if (now < g_nextSearch) return false;
    g_nextSearch = now + 1000;
    uint32_t entity = g_wantEntity ? g_wantEntity : FirstAvatar();
    uint32_t unit = entity ? UnitOfEntity(entity) : 0;
    const char* how = "its entity";
    if (!unit || !g_eng.unitFromHandle(unit)) { unit = UnitNearCamera(world, cameraPos); how = "the camera's nearest body"; }
    if (!unit || !g_eng.unitFromHandle(unit)) return false;
    LOG("body: unit %08x found by %s", unit, how);
    bool fresh = g_avatar.unit != unit;
    g_avatar.entity = entity;
    g_avatar.unit = unit;
    if (fresh)
    {
        LOG("body: Helldiver %08x has unit %08x", entity, unit);
        g_avatar.skeleton = false;
        g_avatar.head = -1;
        for (auto& arm : g_avatar.arm) for (int& n : arm) n = -1;
        FindSkeleton();
    }
    return true;
}

/* Two-bone IK: the arm's wrist to wristTarget, the elbow bent towards pole; then the hand's rotation. */
/* ---- as tall as you (0.42) ----
 * HEIGHT only lifted the eye off the Helldiver's neck, and his shoulders, hips and reach stayed where they were. Now he is drawn out: every
 * bone's place in its parent's frame - not the hands' and the head's own - is longer by the same share, so his legs, back and arms are as
 * long as yours, and his armour, which hangs on the bones, goes along. Twice a frame: for the body pass, and again for the engine's
 * world step, after the animation has written its poses anew. Each place is known before it is made longer, so nothing grows twice. */
static float g_size = 1;                 /* this frame's share (1: as the game has him) */
static const int kMaxBones = 160;
static struct { bool on; V3 rest, made; float share; } g_bone[kMaxBones]; /* rest: its place when the skeleton was found; made: as last written */
static uint32_t g_boneOf;                /* ... of this unit */
static float g_armRest[2][2];            /* the upper arm's and the forearm's own lengths */
static float g_reach[2] = {1, 1};        /* your arm's length against his, learnt as you reach out */
static bool g_armLong[2];                /* this frame's arm is drawn out: its places go with its turns */
static V3 g_wristAim[2];                 /* where the wrist was to go this frame (world) */
static bool g_wristAimed[2];
static uintptr_t SceneGraphBlock();

static bool Near(V3 a, V3 b) { return fabsf(a.x - b.x) < 1e-5f && fabsf(a.y - b.y) < 1e-5f && fabsf(a.z - b.z) < 1e-5f; }
static void KnowBones()
{
    if (g_boneOf == g_avatar.unit) return;
    g_boneOf = g_avatar.unit;
    memset(g_bone, 0, sizeof g_bone);
    g_reach[0] = g_reach[1] = 1;
    for (int i = 1; i < g_nodeCount && i < kMaxBones; i++)
    {
        const float* lp = g_eng.localPose(g_avatar.unit, i);
        float p[12];
        if (!lp || g_hf->read((uintptr_t)lp, p, sizeof p)) continue;
        bool own = false; /* (the hands' and the head's own bones) */
        for (int k = Parent(i), guard = 0; k >= 0 && guard < 64 && !own; k = Parent(k), guard++) own = k == g_avatar.head || k == g_avatar.arm[0][2] || k == g_avatar.arm[1][2];
        g_bone[i].rest = g_bone[i].made = {p[9], p[10], p[11]};
        g_bone[i].on = !own;
    }
    for (int h = 0; h < 2; h++)
        for (int j = 0; j < 2; j++) { int n = g_avatar.arm[h][j + 1]; g_armRest[h][j] = n > 0 && n < kMaxBones ? Len(g_bone[n].rest) : 0; }
}
/* the local poses (64 bytes each: 3 x 3 turns, the place, the scale) drawn out, in place */
static void DrawOut(uint8_t* local)
{
    for (int i = 1; i < g_nodeCount && i < kMaxBones; i++)
    {
        auto& b = g_bone[i];
        if (!b.on) continue;
        V3* p = (V3*)(local + (size_t)i * 0x40 + 36);
        if (Near(*p, b.made) && !Near(b.made, b.rest)) continue; /* (still as it was made) */
        if (Len(*p) > 1.6f * Len(b.rest) + 0.25f) continue;      /* (not a place of his bones: left alone) */
        b.share = g_size;
        b.made = *p * g_size;
        *p = b.made;
    }
}
void BodySize(float share)
{
    g_size = Clampf(share, 0.8f, 1.2f);
    if (!g_avatar.skeleton || !Alive()) return;
    KnowBones();
    if (fabsf(g_size - 1) < 0.002f) { g_size = 1; return; }
    uintptr_t sgb = SceneGraphBlock(), local = 0;
    if (!sgb || g_hf->read(sgb + 0x10, &local, 8) || !local) return;
    /* (an address of the game's own, written as the world step's hook writes it - once it reads as these poses) */
    const float* lp = NULL;
    const int looks[3] = {1, g_avatar.arm[1][1], g_avatar.head};
    for (int n : looks)
    {
        float a[12], b[12];
        const float* p = n > 0 && n < g_nodeCount ? g_eng.localPose(g_avatar.unit, n) : NULL;
        bool same = p && !g_hf->read((uintptr_t)p, a, sizeof a) && !g_hf->read(local + (uintptr_t)n * 0x40, b, sizeof b);
        for (int i = 0; i < 12 && same; i++) same = fabsf(a[i] - b[i]) < 1e-4f;
        if (n == 1) lp = p;
        if (same) continue;
        static int logs;
        if (logs++ < 5) LOG("body: his bones' own places are not where they were looked for (node %d): HEIGHT lifts the eye alone", n);
        g_size = 1;
        return;
    }
    /* (here through the engine's own function: it works out anew only what it is told has changed. Written straight into its poses, as the world
     * step's hook may, the hips stayed where they were in this pass and not in the picture - the whole upper body 10 cm off in the lab) */
    for (int i = 1; i < g_nodeCount && i < kMaxBones; i++)
    {
        auto& b = g_bone[i];
        float pose[16];
        if (!b.on || Len(b.rest) < 1e-4f || g_hf->read(local + (uintptr_t)i * 0x40, pose, sizeof pose)) continue;
        V3 p = {pose[9], pose[10], pose[11]};
        if (Near(p, b.made) && !Near(b.made, b.rest)) p = p * (1 / (b.share > 0 ? b.share : 1)); /* (as it was made last: back, and made anew) */
        else if (Len(p) > 1.6f * Len(b.rest) + 0.25f) continue;
        b.share = g_size;
        b.made = p * g_size;
        pose[9] = b.made.x; pose[10] = b.made.y; pose[11] = b.made.z;
        g_eng.setLocalPose(g_avatar.unit, i, pose);
    }
    (void)lp;
    void *world = g_eng.mainWorld(), *unit = UnitPtr();
    if (world && unit) g_eng.updateUnit(world, unit);
}
float BodyShare() { return g_size; }
/* how far the drawn hand is from where it was to be (world), once this frame's bones are drawn; false: not set this frame */
bool BodyWristMiss(int hand, V3* miss)
{
    V3 w;
    if (!g_wristAimed[hand] || !BodyNodeWorld(g_avatar.arm[hand][2], &w, NULL)) return false;
    *miss = g_wristAim[hand] - w;
    return true;
}
/* a bone's place along its own line: so far from its parent */
static void PlaceAt(int node, float length)
{
    const float* lp = g_eng.localPose(g_avatar.unit, node);
    float pose[16];
    if (!lp || g_hf->read((uintptr_t)lp, pose, sizeof pose)) return;
    V3 p = {pose[9], pose[10], pose[11]};
    float l = Len(p);
    if (l < 0.02f) return;
    p = p * (length / l);
    pose[9] = p.x; pose[10] = p.y; pose[11] = p.z;
    g_eng.setLocalPose(g_avatar.unit, node, pose);
}

void BodySolveArm(int hand, V3 attachPos, const M3& attachRot, V3 bodyRight, V3 bodyForward, bool wrist)
{
    g_armLong[hand] = g_wristAimed[hand] = false;
    const int* arm = g_avatar.arm[hand];
    if (arm[0] < 0 || !Alive()) return;
    V3 S, E, W, A;
    M3 rs, re, rw, ra;
    if (!BodyNodeWorld(arm[0], &S, &rs) || !BodyNodeWorld(arm[1], &E, &re) || !BodyNodeWorld(arm[2], &W, &rw) || !BodyNodeWorld(arm[3], &A, &ra)) return;

    /* The hand's rotation and the wrist's place that put the attach node (the weapon) at the controller. The attach
     * node's place in the hand is the weapon grip's while a weapon is held; holding the stratagem beacon (or a grenade)
     * the game holds it otherwise, and 0.10 then turned the hand to put the beacon's grip at the controller - the hand
     * pointed almost backwards. So the right hand keeps the weapon grip's relation, learnt while a weapon was out. */
    M3 attachLocal = MNormRows(MMul(ra, MT(rw)));                 /* attach in the hand's frame */
    /* the hand on the forearm as it lies with the arm hanging (BodyCaptureRest) - not as this moment's animation bends it: with the stratagems'
     * the forearm turned its screen, and the keys on it, away from you */
    const M3 handLies = g_liesKnown ? g_lies[hand] : MNormRows(MMul(rw, MT(re)));
    V3 attachOffset = {Dot(A - W, rw.r[0]), Dot(A - W, rw.r[1]), Dot(A - W, rw.r[2])};
    static M3 gripLocal[2];
    static V3 gripOffset[2];
    static bool gripKnown[2];
    bool weapon = g_selection >= 1 && g_selection <= 3 && g_heldEntity; /* (nothing held: a stim being used) */
    if (weapon && Len(attachOffset) < 0.2f && !g_attachMoved[hand]) { gripLocal[hand] = attachLocal; gripOffset[hand] = attachOffset; gripKnown[hand] = true; }
    else if (gripKnown[hand] && (!weapon || g_attachMoved[hand] || Len(attachOffset) >= 0.2f)) { attachLocal = gripLocal[hand]; attachOffset = gripOffset[hand]; }
    M3 handWant = MNormRows(MMul(MT(attachLocal), attachRot));     /* W_a = L_a * W_h  =>  W_h = L_a^T * W_a */
    V3 wristTarget = attachPos - VxM(attachOffset, handWant);
    if (wrist) { handWant = MNormRows(attachRot); wristTarget = attachPos; } /* (the wrist's own place given: a gun's left-hand joint) */
    g_wristAim[hand] = wristTarget;
    g_wristAimed[hand] = true;

    float a = Len(E - S), b = Len(W - E);
    if (a < 0.05f || b < 0.05f) return;
    /* A target beyond the arm's reach: the collar bone turns towards it first (up to 20 degrees, more the further the
     * target), as a shoulder reaches forward - the hand gets about 6 cm further (the 0.12 log: the right hand 4-17 cm
     * short of the controller at times, the gun drawn away from the real hand). */
    int clav = Parent(arm[0]);
    float over = Len(wristTarget - S) - (a + b) * 0.97f;
    if (clav >= 0 && over > 0)
    {
        V3 C;
        M3 rc;
        if (BodyNodeWorld(clav, &C, &rc))
        {
            V3 from = Norm(S - C), to = Norm(wristTarget - C), axis = Cross(from, to);
            float ang = acosf(Clampf(Dot(from, to), -1, 1)), turn = fminf(ang, 20 * kDeg) * Clampf(over / 0.12f, 0, 1);
            if (turn > 0.2f * kDeg && Len(axis) > 1e-4f && SetWorldRotation(clav, MRotRows(QAxisAngle(axis, turn), rc)))
            {
                g_clavMoved[hand] = true;
                if (!BodyNodeWorld(arm[0], &S, &rs) || !BodyNodeWorld(arm[1], &E, &re) || !BodyNodeWorld(arm[2], &W, &rw)) return;
            }
        }
    }
    /* Your arm is not as long as his: reach further than he can, and his grows to it, for good - both its bones by the same share, so the elbow
     * bends where yours does from then on (a third of a second to learn; 30% at most). A hand out of any arm's reach still stops short. */
    float own = (g_armRest[hand][0] + g_armRest[hand][1]) * g_size;
    if (own > 0.3f)
    {
        float need = Len(wristTarget - S) / (own * 0.985f);
        /* (learnt only with his upper body under your head - not in the pod, a dive or thrown about - and from a reach held for half a second; let go
         * again over a minute or two without one as long) */
        static double longSince[2], before[2];
        double now = NowSeconds();
        float dt = Clampf((float)(now - before[hand]), 0, 0.1f);
        before[hand] = now;
        if (wrist || !g_torsoDone || need < g_reach[hand] + 0.01f || need > 1.35f) longSince[hand] = now;
        else if (now - longSince[hand] > 0.5) g_reach[hand] += (fminf(need, 1.2f) - g_reach[hand]) * Clampf(dt * 2, 0, 1);
        g_reach[hand] += (1 - g_reach[hand]) * dt / 90;
        float k = Clampf(fmaxf(g_reach[hand], need), 1, g_torsoDone ? 1.3f : 1.1f);
        if (k > 1.004f)
        {
            PlaceAt(arm[1], g_armRest[hand][0] * g_size * k);
            PlaceAt(arm[2], g_armRest[hand][1] * g_size * k);
            void *world = g_eng.mainWorld(), *unit = UnitPtr();
            if (world && unit) g_eng.updateUnit(world, unit);
            g_armLong[hand] = true;
            if (!BodyNodeWorld(arm[0], &S, &rs) || !BodyNodeWorld(arm[1], &E, &re) || !BodyNodeWorld(arm[2], &W, &rw)) return;
            a = Len(E - S); b = Len(W - E);
        }
    }
    V3 toT = wristTarget - S;
    float d = Clampf(Len(toT), fabsf(a - b) + 0.01f, a + b - 0.001f);
    V3 dir = Norm(toT, Norm(W - S));
    float side = hand == 1 ? 1.0f : -1.0f;
    V3 pole = E + V3{0, 0, -0.35f} + bodyRight * (0.2f * side) - bodyForward * 0.1f;
    V3 poleDir = pole - S;
    V3 bend = Norm(poleDir - dir * Dot(poleDir, dir), Norm(Cross(dir, bodyRight)));
    float cosA = Clampf((a * a + d * d - b * b) / (2 * a * d), -1, 1);
    V3 elbowWant = S + dir * (a * cosA) + bend * (a * sqrtf(1 - cosA * cosA));

    /* Upper arm: swing its bone onto the new elbow. */
    SetWorldRotation(arm[0], MRotRows(QFromTo(Norm(E - S), Norm(elbowWant - S)), rs));
    /* Forearm: swing onto the wrist target - and turned about its own length with the hand (0.42), as the two bones of a real one are: up to 0.41
     * only the hand turned, the sleeve wrung thin at the wrist, and the armour's own screen stayed where the animation had it. How far: what
     * the hand is turned beyond the way it lies on the forearm in the game's own pose, seven parts of eight. */
    V3 E2, W2;
    M3 re2;
    if (!BodyNodeWorld(arm[1], &E2, &re2) || !BodyNodeWorld(arm[2], &W2, NULL)) return;
    V3 along = Norm(wristTarget - E2, Norm(W2 - E2));
    M3 swung = MRotRows(QFromTo(Norm(W2 - E2), along), re2), lies = MNormRows(MMul(handLies, swung));
    Q turn = QMul(QFromAxes(handWant.r[0], handWant.r[1], handWant.r[2]), QConj(QFromAxes(lies.r[0], lies.r[1], lies.r[2])));
    static float wrung[2];
    float twist = 2 * atan2f(Dot({turn.x, turn.y, turn.z}, along), turn.w);
    twist = wrung[hand] + WrapRad(twist - wrung[hand]); /* (no leap where a half turn either way is the same) */
    if (fabsf(twist) > 200 * kDeg) twist = WrapRad(twist);
    wrung[hand] = twist;
    SetWorldRotation(arm[1], MNormRows(MRotRows(QAxisAngle(along, Clampf(twist, -140 * kDeg, 140 * kDeg) * 0.875f), swung)));
    /* Hand: the controller's orientation. */
    SetWorldRotation(arm[2], handWant);

    /* How close the wrist came (the scene graph after the writes): tells whether the bone writes take. */
    V3 W3;
    M3 R3;
    if (BodyNodeWorld(arm[2], &W3, &R3))
    {
        g_ikError[hand] += Len(W3 - wristTarget); g_ikReach[hand] += Len(wristTarget - S) - (a + b); g_ikCount[hand]++;
        g_wristPos[hand] = W3;
        g_wristRot[hand] = R3;
        g_wristSolved[hand] = true;
    }
}

uint32_t BodyAvatarEntity() { return g_avatar.entity ? g_avatar.entity : g_wantEntity; }

/* Moves a node by a world offset (its local position, in its parent's frame). */
static bool MoveNode(int node, V3 worldDelta)
{
    if (!Alive()) return false;
    int parent = Parent(node);
    M3 pr = {{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
    if (parent >= 0 && !BodyNodeWorld(parent, NULL, &pr)) return false;
    const float* lp = g_eng.localPose(g_avatar.unit, node);
    float pose[16];
    if (!lp || g_hf->read((uintptr_t)lp, pose, sizeof pose)) return false;
    pose[9] += Dot(worldDelta, pr.r[0]);
    pose[10] += Dot(worldDelta, pr.r[1]);
    pose[11] += Dot(worldDelta, pr.r[2]);
    g_eng.setLocalPose(g_avatar.unit, node, pose);
    void* world = g_eng.mainWorld();
    void* unit = UnitPtr();
    if (world && unit) g_eng.updateUnit(world, unit);
    return true;
}

/* ---- the torso follows the headset ----
 * The game's upper body leans and twists with its animation: walking sway, the rifle stance while aiming (the right
 * shoulder well back), the stratagem pose. A VR player's torso stands under the head, facing about where the head
 * does, so the arms reaching from the game's shoulders often could not reach the controllers (0.9 log: the right hand
 * 15-28 cm beyond its reach in missions) and the camera carried the animation's sway. Now the upper body takes the
 * standing pose (taken on the ship), turned to the chest's yaw, leaned at the lower spine and moved so that the head
 * bone lands under the eye. The legs keep the game's animation. */
static void LearnFlip(const M3& root);

bool BodyCaptureRest()
{
    if (!g_torsoFound || !Alive()) return false;
    V3 root, head;
    M3 rr;
    if (!BodyNodeWorld(0, &root, &rr) || !BodyNodeWorld(g_torso[T_HEAD], &head, NULL)) return false;
    M3 rest[T_COUNT];
    for (int i = 0; i < T_COUNT; i++)
    {
        M3 w;
        if (!BodyNodeWorld(g_torso[i], NULL, &w)) return false;
        rest[i] = MNormRows(MMul(w, MT(rr)));
    }
    V3 d = head - root;
    V3 hl = V3{Dot(d, rr.r[0]), Dot(d, rr.r[1]), Dot(d, rr.r[2])} * (1 / g_size);
    if (hl.z < 1.3f || hl.z > 2.3f || fabsf(hl.x) > 0.25f || fabsf(hl.y) > 0.25f) return false; /* not standing */
    memcpy(g_torsoRest, rest, sizeof rest);
    g_headRest = hl;
    g_restOk = true;
    LearnFlip(rr);
    g_liesKnown = true;
    for (int h = 0; h < 2; h++)
    {
        M3 f, w;
        if (BodyNodeWorld(g_avatar.arm[h][1], NULL, &f) && BodyNodeWorld(g_avatar.arm[h][2], NULL, &w)) g_lies[h] = MNormRows(MMul(w, MT(f)));
        else g_liesKnown = false;
    }
    g_restNodes = g_nodeCount;
    LOG("body: the standing pose for the torso: the head %.0f cm up, %.0f cm ahead, %.0f cm right of the feet", (double)(hl.z * 100),
        (double)(hl.y * 100), (double)(hl.x * 100));
    return true;
}

bool BodyRestKnown() { return g_restOk && g_torsoFound; }
/* His right wrist as his left one lies, seen in a mirror (both in one frame, its first axis to the right). The two hands' bones are each other's
 * mirror pictures but for the sense of some axes: which, the standing pose says (BodyCaptureRest). */
static float g_flip[3] = {1, -1, 1};
M3 BodyMirrorWrist(const M3& left)
{
    M3 m;
    for (int i = 0; i < 3; i++) m.r[i] = V3{-left.r[i].x, left.r[i].y, left.r[i].z} * g_flip[i];
    return m;
}
static void LearnFlip(const M3& root)
{
    M3 w[2];
    for (int h = 0; h < 2; h++) if (!BodyNodeWorld(g_avatar.arm[h][2], NULL, &w[h])) return;
    M3 l = MMul(w[0], MT(root)), r = MMul(w[1], MT(root));
    float d[3], f[3];
    for (int i = 0; i < 3; i++) { d[i] = Dot(r.r[i], V3{-l.r[i].x, l.r[i].y, l.r[i].z}); f[i] = d[i] < 0 ? -1.0f : 1.0f; }
    LOG("body: the right wrist against the left one's mirror picture: %.2f %.2f %.2f", (double)d[0], (double)d[1], (double)d[2]);
    if (f[0] * f[1] * f[2] < 0) memcpy(g_flip, f, sizeof g_flip); /* (a mirror picture turned back into a hand: an odd number of axes) */
}
V3 BodyHeadRest() { return g_headRest * g_size; }
float BodyHeadTall() { return g_headRest.z; }

static float g_torsoLean, g_torsoShift; /* stats: degrees and metres, summed */
static float g_torsoSpine, g_torsoGap;  /* stats: the lower spine's horizontal distance from the feet, the head's from its target before the lean */
static int g_torsoCount;

bool BodyTorso(float chestYaw, V3 headTarget, M3* frame)
{
    if (!g_restOk || !g_torsoFound || !Alive()) return false;
    float c = cosf(chestYaw), s = sinf(chestYaw);
    M3 F = {{{s, -c, 0}, {c, s, 0}, {0, 0, 1}}}; /* rows: right, forward, up */
    V3 feet, spine;
    if (BodyNodeWorld(0, &feet, NULL) && BodyNodeWorld(g_torso[T_SPINE1], &spine, NULL)) { V3 o = spine - feet; o.z = 0; g_torsoSpine += Len(o); }
    for (int i = 0; i < T_COUNT; i++)
        if (!SetWorldRotation(g_torso[i], MMul(g_torsoRest[i], F))) return false;
    V3 P, H;
    M3 W1;
    if (!BodyNodeWorld(g_torso[T_SPINE1], &P, &W1) || !BodyNodeWorld(g_torso[T_HEAD], &H, NULL)) return false;
    /* lean at the lower spine towards the head's place (up to 35 degrees), then move the rest of the way */
    V3 d = headTarget - H;
    d.z = 0;
    float L = Len(H - P), dl = Len(d), lean = 0;
    g_torsoGap += dl;
    if (dl > 0.003f && L > 0.2f)
    {
        lean = asinf(Clampf(dl / L, 0, sinf(35 * kDeg)));
        V3 axis = Norm(Cross(V3{0, 0, 1}, d * (1.0f / dl)), {1, 0, 0});
        SetWorldRotation(g_torso[T_SPINE1], MRotRows(QAxisAngle(axis, lean), W1));
        BodyNodeWorld(g_torso[T_HEAD], &H, NULL);
    }
    V3 res = headTarget - H;
    float rl = Len(res);
    if (rl > 0.6f) res = res * (0.6f / rl);
    if (rl > 0.002f) MoveNode(g_torso[T_SPINE1], res);
    g_torsoLean += lean / kDeg;
    g_torsoShift += fminf(rl, 0.6f);
    g_torsoCount++;
    if (frame) *frame = F;
    g_torsoDone = true;
    return true;
}

/* The right hand pointing its index finger (the stratagem keypad): the index straight along the hand, the middle, ring
 * and little fingers curled into the palm; the thumb as the game has it. After the arm IK, the same frame. */
void BodyPointRight(V3 pointDir)
{
    if (!g_fingersFound || !Alive()) return;
    int hand = g_avatar.arm[1][2];
    V3 wrist, idx0;
    M3 hr;
    if (!BodyNodeWorld(hand, &wrist, &hr) || !BodyNodeWorld(g_finger[1][0], &idx0, NULL)) return;
    /* the hand turned so its index knuckle line runs along the controller's pointing ray (0.10 kept the grip's turn:
     * the finger pointed where the gun's grip points, nowhere near the controller's ray) */
    V3 want = Norm(pointDir, Norm(idx0 - wrist, {1, 0, 0}));
    SetWorldRotation(hand, MRotRows(QFromTo(Norm(idx0 - wrist, want), want), hr));
    V3 pinky0, mid0;
    if (!BodyNodeWorld(hand, &wrist, NULL) || !BodyNodeWorld(g_finger[1][0], &idx0, NULL) || !BodyNodeWorld(g_finger[4][0], &pinky0, NULL) ||
        !BodyNodeWorld(g_finger[2][0], &mid0, NULL)) return;
    V3 f = Norm(mid0 - wrist, want);
    V3 lat = Norm(idx0 - pinky0, {0, 1, 0});
    lat = Norm(lat - f * Dot(lat, f), lat);
    V3 palm = Norm(Cross(lat, f), {0, 0, -1}); /* right hand: the palm's side */
    V3 k = Norm(Cross(f, palm), lat);          /* turning about +k bends along f towards the palm */
    for (int j = 0; j < 2; j++)
    {
        V3 a, b;
        M3 r;
        if (!BodyNodeWorld(g_finger[1][j], &a, &r) || !BodyNodeWorld(g_finger[1][j + 1], &b, NULL)) return;
        SetWorldRotation(g_finger[1][j], MRotRows(QFromTo(Norm(b - a, want), want), r));
    }
    static const float curl[2] = {80 * kDeg, 170 * kDeg};
    for (int fi = 2; fi < 5; fi++)
        for (int j = 0; j < 3; j++)
        {
            V3 a, b;
            M3 r;
            if (!BodyNodeWorld(g_finger[fi][j], &a, &r)) break;
            if (j < 2 && BodyNodeWorld(g_finger[fi][j + 1], &b, NULL))
            {
                V3 bent = QRot(QAxisAngle(k, curl[j]), f);
                SetWorldRotation(g_finger[fi][j], MRotRows(QFromTo(Norm(b - a, f), bent), r));
            }
            else SetWorldRotation(g_finger[fi][j], MRotRows(QAxisAngle(k, 60 * kDeg), r));
        }
    /* the thumb tucked against the middle finger */
    for (int j = 0; j < 2; j++)
    {
        M3 r;
        if (BodyNodeWorld(g_finger[0][j], NULL, &r)) SetWorldRotation(g_finger[0][j], MRotRows(QAxisAngle(k, 25 * kDeg), r));
    }
    g_fingersDone = true;
}

/* The drawn index fingertip (world), whatever pose the finger is in. */
bool BodyIndexTip(V3* tip)
{
    if (!g_fingersFound) return false;
    V3 a, b;
    if (!BodyNodeWorld(g_finger[1][1], &a, NULL) || !BodyNodeWorld(g_finger[1][2], &b, NULL)) return false;
    *tip = b + Norm(b - a, {1, 0, 0}) * 0.022f;
    return true;
}

/* A hand's wield node as drawn (world). */
bool BodyAttachWorld(int hand, V3* p, M3* r)
{
    int a = g_avatar.arm[hand][3];
    return a >= 0 && BodyNodeWorld(a, p, r);
}

/* lab: each bone as the body pass left it against as it is drawn: the first of a line that is off */
static V3 g_keep[kMaxBones];
void BodyLabKeep() { for (int i = 0; i < g_nodeCount && i < kMaxBones; i++) if (!BodyNodeWorld(i, &g_keep[i], NULL)) g_keep[i] = {0, 0, 0}; }
void BodyLabDrift()
{
    char line[400] = "";
    int used = 0;
    V3 r;
    if (!BodyNodeWorld(0, &r, NULL)) return;
    V3 root = r - g_keep[0];
    for (int i = 1; i < g_nodeCount && i < kMaxBones && used < 330; i++)
    {
        V3 p, q;
        int up = Parent(i);
        if (Len(g_keep[i]) < 0.01f || !BodyNodeWorld(i, &p, NULL) || up < 0 || !BodyNodeWorld(up, &q, NULL)) continue;
        float off = Len(p - g_keep[i] - root), above = Len(q - g_keep[up] - root);
        if (off > 0.01f && above < 0.01f) used += snprintf(line + used, sizeof line - (size_t)used, " %d:%d %.1f cm (place %.3f, was %.3f)", i, up, (double)(off * 100), (double)Len(p - q), (double)Len(g_keep[i] - g_keep[up]));
    }
    LOG("lab: bones off between the body pass and the picture:%s", used ? line : " none");
}

/* ---- arm overrides for the engine's world-from-local step ----
 * The scene update re-applies the animation's local poses in its jobs and then works out world matrices from them
 * (0x596600 / 0x596F80) - after any point a mod can reach from the game thread. So the IK runs on the game thread before
 * the scene update as before, its resulting local rotations (3x3, the first 36 bytes of a node's 64-byte local pose)
 * are captured here, and the world-from-local hook writes them back into the Helldiver's local poses just before its
 * world matrices are made. Double-buffered: the game thread fills the back while jobs may read the front. */
struct Override { int node; int floats; float v[12]; }; /* the local pose's rotation (9), or rotation and position (12) */
static const int kMaxOverrides = 48;
static Override g_ovr[2][kMaxOverrides];
static volatile LONG g_ovrCount[2], g_ovrFront;
static volatile uintptr_t g_ovrSg;
/* The local pose array the overrides were taken from, and how many nodes it has: the world step writes them back only
 * into that same array. A unit destroyed and another made in its memory (0.11 lab: the ship's spawn, a weapon drawn as
 * the intro's Helldiver went) would otherwise have got 30 bones' poses written past its own few - corrupting the
 * renderer's data, and the game crashed. */
static volatile uintptr_t g_ovrLocal;
static volatile LONG g_ovrNodes;
extern volatile LONG g_ovrMismatch;
/* (by the hand that holds it: 1 the right's item to the left hand, 0 the left's to the right) */
static struct { bool on; V3 pos; M3 rot; } g_item[2];
void BodyItemToLeft(bool on, V3 attachPos, const M3& attachRot) { g_item[1] = {on, attachPos, attachRot}; }
void BodyItemToRight(bool on, V3 attachPos, const M3& attachRot) { g_item[0] = {on, attachPos, attachRot}; }

static uintptr_t SceneGraphOf(uintptr_t unit)
{
    uintptr_t table = 0, graph = 0;
    if (!unit || g_hf->read(unit, &table, 8) || g_hf->read(table + 0xE8, &graph, 8) || !graph) return 0;
    uintptr_t sg = ((uintptr_t(*)(uintptr_t))graph)(unit);
    return sg ? sg + 0x10 : 0;
}
static uintptr_t SceneGraphBlock() { return SceneGraphOf((uintptr_t)UnitPtr()); }

/* (0.44) One node of the held gun's own put elsewhere - its magazine in the other hand while it is reloaded by hand (game.cpp): its
 * local pose written in at the gun's world step, as the Helldiver's bones are, two copies by turns. 15 floats: the rotation's rows,
 * the place, the scale - as the engine keeps a local pose. */
struct GunNode { uintptr_t sg = 0, local = 0; int node = -1; float v[15] = {}; };
static GunNode g_gunNode[2];
static volatile LONG g_gunFront, g_gunOn;
static M3 MInverse(const M3& m)
{
    V3 a = m.r[0], b = m.r[1], c = m.r[2];
    V3 x = Cross(b, c), y = Cross(c, a), z = Cross(a, b);
    float det = Dot(a, x);
    if (fabsf(det) < 1e-12f) return {{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
    float k = 1.0f / det;
    /* (the inverse's columns are x, y, z over the determinant: its rows are theirs taken across) */
    return MT({{x * k, y * k, z * k}});
}
bool BodyGunNodePose(uint32_t unit, int node, int parent, V3 pos, const M3& rot, float scale, float* v)
{
    const float* pw = unit && parent >= 0 && node >= 0 ? g_eng.worldPose(unit, parent) : NULL;
    float w[16];
    if (!pw || g_hf->read((uintptr_t)pw, w, sizeof w) || !(fabsf(w[12]) < 1e6f)) return false;
    /* a child's world = its local (rows scaled, then the place) times its parent's world, rows as vectors: so local = world times the
     * parent's inverse */
    M3 p = {{{w[0], w[1], w[2]}, {w[4], w[5], w[6]}, {w[8], w[9], w[10]}}};
    M3 pi = MInverse(p);
    for (int r = 0; r < 3; r++)
    {
        V3 l = VxM(rot.r[r] * scale, pi);
        float s = Len(l);
        V3 u = s > 1e-9f ? l * (1.0f / s) : V3{r == 0 ? 1.0f : 0, r == 1 ? 1.0f : 0, r == 2 ? 1.0f : 0};
        v[r * 3] = u.x; v[r * 3 + 1] = u.y; v[r * 3 + 2] = u.z;
        v[12 + r] = s;
    }
    V3 lp = VxM(pos - V3{w[12], w[13], w[14]}, pi);
    v[9] = lp.x; v[10] = lp.y; v[11] = lp.z;
    return true;
}
void BodyGunNodeSet(uint32_t unit, int node, const float* v)
{
    uintptr_t u = v && unit && node >= 0 ? (uintptr_t)g_eng.unitFromHandle(unit) : 0, sgb = u ? SceneGraphOf(u) : 0, local = 0;
    if (!sgb || g_hf->read(sgb + 0x10, &local, 8) || !local) { InterlockedExchange(&g_gunOn, 0); return; }
    LONG back = 1 - g_gunFront;
    GunNode& g = g_gunNode[back];
    g.sg = sgb;
    g.local = local;
    g.node = node;
    memcpy(g.v, v, sizeof g.v);
    InterlockedExchange(&g_gunFront, back);
    InterlockedExchange(&g_gunOn, 1);
}

void BodyCaptureOverrides()
{
    if (!Alive()) { BodyClearOverrides(); return; }
    LONG back = 1 - g_ovrFront;
    int n = 0;
    /* parents first does not matter here (the world step works them all out after), but the list is: torso, arms, fingers */
    int nodes[kMaxOverrides], floats[kMaxOverrides], count = 0;
    if (g_torsoDone)
        for (int i = 0; i < T_COUNT; i++) { nodes[count] = g_torso[i]; floats[count++] = i == T_SPINE1 ? 12 : 9; }
    for (int h = 0; h < 2; h++)
    {
        /* a collar bone the arm turned (already in the list when the torso follows the head) */
        int clav = g_clavMoved[h] && !g_torsoDone ? Parent(g_avatar.arm[h][0]) : -1;
        if (clav >= 0) { nodes[count] = clav; floats[count++] = 9; }
        g_clavMoved[h] = false;
        for (int j = 0; j < 3; j++) { nodes[count] = g_avatar.arm[h][j]; floats[count++] = j && g_armLong[h] ? 12 : 9; }
    }
    if (g_fingersDone)
        for (int f = 0; f < 5; f++)
            for (int j = 0; j < 3; j++) { nodes[count] = g_finger[f][j]; floats[count++] = 9; }
    for (int i = 0; i < count && n < kMaxOverrides - 1; i++)
    {
        int node = nodes[i];
        const float* lp = node >= 0 ? g_eng.localPose(g_avatar.unit, node) : NULL;
        if (!lp) continue;
        Override& o = g_ovr[back][n];
        if (g_hf->read((uintptr_t)lp, o.v, (size_t)floats[i] * sizeof(float))) continue;
        o.node = node;
        o.floats = floats[i];
        n++;
    }
    g_torsoDone = g_fingersDone = false;
    /* a hand's item (on its attach node) in the other hand: the attach node's local pose relative to its own wrist that puts
     * it where the other hand's item goes (local = wanted * wrist^-1; rows are axes, no scale) */
    for (int h = 0; h < 2; h++)
    {
        int attach = g_avatar.arm[h][3];
        if (g_item[h].on && !g_wristSolved[h]) g_wristSolved[h] = BodyNodeWorld(g_avatar.arm[h][2], &g_wristPos[h], &g_wristRot[h]); /* (that arm as the game has it) */
        g_attachMoved[h] = g_item[h].on && g_wristSolved[h] && attach >= 0 && n < kMaxOverrides;
        if (g_attachMoved[h])
        {
            const M3& wr = g_wristRot[h];
            M3 local = MNormRows(MMul(g_item[h].rot, MT(wr)));
            V3 d = g_item[h].pos - g_wristPos[h];
            V3 lp = {Dot(d, wr.r[0]), Dot(d, wr.r[1]), Dot(d, wr.r[2])};
            Override& o = g_ovr[back][n++];
            o.node = attach;
            o.floats = 12;
            for (int r = 0; r < 3; r++) { o.v[r * 3] = local.r[r].x; o.v[r * 3 + 1] = local.r[r].y; o.v[r * 3 + 2] = local.r[r].z; }
            o.v[9] = lp.x; o.v[10] = lp.y; o.v[11] = lp.z;
            static int logged[2];
            if (logged[h]++ == 0) LOG("body: the %s hand's item goes to the other hand (attach node %d, %.0f cm from its wrist)", h ? "right" : "left", attach, (double)(Len(d) * 100));
        }
        g_item[h].on = false;
    }
    g_wristSolved[0] = g_wristSolved[1] = false;
    g_ovrCount[back] = n;
    uintptr_t sgb = SceneGraphBlock(), localArray = 0;
    if (!sgb || g_hf->read(sgb + 0x10, &localArray, 8)) localArray = 0;
    g_ovrSg = sgb;
    g_ovrLocal = localArray;
    g_ovrNodes = g_nodeCount;
    for (int i = 0; i < n; i++)
        if (g_ovr[back][i].node < 0 || g_ovr[back][i].node >= g_nodeCount) { g_ovrCount[back] = 0; n = 0; break; }
    InterlockedExchange(&g_ovrFront, back);
}

void BodyClearOverrides()
{
    LONG back = 1 - g_ovrFront;
    g_ovrCount[back] = 0;
    InterlockedExchange(&g_ovrFront, back);
}

/* (0.44) the bones teammates are told of (netbody.cpp): the torso's and both arms', as the pass turns them; the two hands' attach nodes
 * name the skeleton */
int BodySyncNodes(int* out, int max, int attach[2])
{
    attach[0] = g_avatar.arm[0][3];
    attach[1] = g_avatar.arm[1][3];
    if (!g_avatar.skeleton || attach[0] < 0 || attach[1] < 0 || !Alive()) return 0;
    int n = 0;
    if (g_torsoFound)
        for (int i = 0; i < T_COUNT && n < max; i++) if (g_torso[i] >= 0) out[n++] = g_torso[i];
    for (int h = 0; h < 2; h++)
        for (int j = 0; j < 3 && n < max; j++) if (g_avatar.arm[h][j] >= 0) out[n++] = g_avatar.arm[h][j];
    return n;
}

static void ApplyOwn(void* sg, void* local);
void BodyApplyOverrides(void* sg, void* local)
{
    ApplyOwn(sg, local);
    NetBodyApply(sg, local); /* (teammates' bodies; the lab's loop: after this one's own, so it shows) */
}
static void ApplyOwn(void* sg, void* local)
{
    if (g_gunOn && sg && local)
    {
        const GunNode& g = g_gunNode[g_gunFront];
        if ((uintptr_t)sg == g.sg && (uintptr_t)local == g.local && g.node >= 0) { memcpy((uint8_t*)local + (size_t)g.node * 0x40, g.v, sizeof g.v); return; }
    }
    if (!sg || !local || (uintptr_t)sg != g_ovrSg) return;
    if (!g_ovrLocal || (uintptr_t)local != g_ovrLocal) { InterlockedIncrement(&g_ovrMismatch); return; }
    LONG f = g_ovrFront;
    int n = g_ovrCount[f];
    if (n && g_size != 1) DrawOut((uint8_t*)local);
    for (int i = 0; i < n; i++) memcpy((uint8_t*)local + (size_t)g_ovr[f][i].node * 0x40, g_ovr[f][i].v, (size_t)g_ovr[f][i].floats * sizeof(float));
}

/* Before the scene update the bones' world poses are last frame's: the animation has only written local ones. */
bool BodyUpdate()
{
    if (!Alive()) return false;
    void* world = g_eng.mainWorld();
    void* unit = UnitPtr();
    if (!world || !unit) return false;
    g_eng.updateUnit(world, unit);
    return true;
}

void BodyNear(NearBodies* out)
{
    *out = NearBodies();
    GunPoints gun;
    WeaponsGunPoints(&gun);
    if (gun.haveRoot)
    {
        NearBody& g = out->of[NEAR_GUN];
        g.id = gun.unit; g.at = gun.root; g.rot = gun.rot;
        if (WeaponsHeld().melee) { g.a = gun.root - gun.rot.r[2] * 0.15f; g.b = gun.root + gun.rot.r[2] * 1.05f; g.r = 0.14f; }
        else
        {
            g.a = gun.root - gun.fwd * 0.32f + gun.rot.r[2] * 0.08f;
            g.b = gun.haveMuzzle ? gun.muzzle + gun.fwd * 0.04f : gun.root + gun.fwd * 0.6f + gun.rot.r[2] * 0.1f;
            g.r = 0.17f;
        }
    }
    if (!g_avatar.skeleton || !Alive()) return;
    for (int h = 0; h < 2; h++)
    {
        const int* arm = g_avatar.arm[h];
        V3 S, E, W, A;
        M3 rs, re, rw;
        if (arm[0] < 0 || !BodyNodeWorld(arm[0], &S, &rs) || !BodyNodeWorld(arm[1], &E, &re) || !BodyNodeWorld(arm[2], &W, &rw)) continue;
        /* (the hand lies on from the forearm, the attach node says nothing while it holds something for the other hand) */
        V3 palm = arm[3] >= 0 && BodyNodeWorld(arm[3], &A, NULL) && Len(A - W) < 0.2f && Len(A - W) > 0.03f ? Norm(A - W) : Norm(W - E);
        NearBody* b = &out->of[h ? NEAR_RHAND : NEAR_LHAND];
        b[0].id = b[1].id = b[2].id = g_avatar.unit;
        b[0].at = W; b[0].rot = rw; b[0].a = W; b[0].b = W + palm * 0.17f; b[0].r = 0.09f;
        b[1].at = E; b[1].rot = re; b[1].a = E; b[1].b = W; b[1].r = 0.09f;
        b[2].at = S; b[2].rot = rs; b[2].a = S; b[2].b = E; b[2].r = 0.12f;
    }
    int chest = g_avatar.arm[1][0] >= 0 ? Parent(Parent(g_avatar.arm[1][0])) : -1;
    V3 C;
    M3 rc;
    if (chest > 0 && BodyNodeWorld(chest, &C, &rc))
    {
        NearBody& b = out->of[NEAR_CHEST];
        b.id = g_avatar.unit; b.at = C; b.rot = rc; b.a = C - V3{0, 0, 0.35f}; b.b = C + V3{0, 0, 0.12f}; b.r = 0.28f;
    }
}

bool BodyForearmTurn(int hand, M3* rot) { return g_avatar.arm[hand][1] >= 0 && BodyNodeWorld(g_avatar.arm[hand][1], NULL, rot); }
bool BodyForearm(int hand, V3* elbow, V3* wrist)
{
    const int* arm = g_avatar.arm[hand];
    return arm[1] >= 0 && BodyNodeWorld(arm[1], elbow, NULL) && BodyNodeWorld(arm[2], wrist, NULL);
}

volatile LONG g_ovrMismatch;
void BodyStats()
{
    LONG mism = InterlockedExchange(&g_ovrMismatch, 0);
    if (mism) LOG("body: %ld world steps of the Helldiver's scene graph had another pose array than the one the arms were set in; not written", mism);
    if (g_torsoCount)
    {
        LOG("body: torso follows the head: leaned %.1f deg and moved %.1f cm on average (%d frames); the lower spine %.1f cm from the feet, "
            "the head %.1f cm from its target before the lean", (double)(g_torsoLean / g_torsoCount), (double)(g_torsoShift / g_torsoCount * 100),
            g_torsoCount, (double)(g_torsoSpine / g_torsoCount * 100), (double)(g_torsoGap / g_torsoCount * 100));
        g_torsoLean = g_torsoShift = g_torsoSpine = g_torsoGap = 0;
        g_torsoCount = 0;
    }
    for (int h = 0; h < 2; h++)
        if (g_ikCount[h])
        {
            LOG("body: %s arm IK: wrist %.1f cm from its target on average; target %.1f cm %s the arm's reach", h ? "right" : "left",
                (double)(g_ikError[h] / g_ikCount[h] * 100), (double)fabsf(g_ikReach[h] / g_ikCount[h] * 100),
                g_ikReach[h] > 0 ? "beyond" : "within");
            g_ikError[h] = g_ikReach[h] = 0;
            g_ikCount[h] = 0;
        }
}

void BodyHideHead()
{
    if (g_avatar.head <= 0 || !Alive()) return;
    const float* lp = g_eng.localPose(g_avatar.unit, g_avatar.head);
    float pose[16];
    if (!lp || g_hf->read((uintptr_t)lp, pose, sizeof pose)) return;
    pose[12] = pose[13] = pose[14] = 0.001f;
    g_eng.setLocalPose(g_avatar.unit, g_avatar.head, pose);
    void* world = g_eng.mainWorld();
    void* unit = UnitPtr();
    if (world && unit) g_eng.updateUnit(world, unit);
}
