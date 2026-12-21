/* Shots from the right controller.
 *
 * RealizePellet emits every pellet of a ProjectileWeapon shot with its transform (rows right +0x00, direction +0x10, up
 * +0x20, position +0x30). For the local Helldiver's shots each pellet is turned by the rotation that takes the game's
 * aim onto the gun's (so a shotgun keeps its spread) and leaves from its barrel as drawn (game.cpp says where, from the gun's
 * own points: WeaponsGunPoints). (Throws: game.cpp turns the game's aim to the hand's direction before the game's own throw.) */
#include "common.h"
#include "weaponnames.h"

uint32_t g_heldEntity, g_selection;

struct Aim { bool valid, bothHands; V3 origin, dir, gameDir, camPos; ULONGLONG at; };
static Aim g_aim;
static SRWLOCK g_aimLock = SRWLOCK_INIT;
static HfFn_RealizePellet g_realize;
static volatile LONG g_redirected, g_passed;
static volatile LONG g_offBore, g_offBoreN; /* the game's own muzzle off the line the shots leave by: mm, added up */

void WeaponsSetAim(bool valid, V3 origin, V3 dir, V3 gameDir, V3 camPos, bool bothHands)
{
    AcquireSRWLockExclusive(&g_aimLock);
    g_aim = {valid, bothHands, origin, Norm(dir), Norm(gameDir), camPos, GetTickCount64()};
    ReleaseSRWLockExclusive(&g_aimLock);
}

/* Where the game aims (0.19). It fires each pellet from its muzzle toward the point its camera's ray hits, not along the
 * camera's forward: the pellet's line and the camera's ray meet there, and how far along the ray that is - the target's
 * distance - is kept from the last 30 s of shots (the median: spread makes each one rough, the lines being nearly
 * parallel; 0.19 kept 8 s, and the aim fell back to 20 m between bursts). 0.18 turned pellets by the camera's forward onto the gun, so shots - and the laser, aimed at a fixed 20 m -
 * kept the parallax between the muzzle and the camera behind the Helldiver (the 0.18 test: "not 1 to 1"). */
struct Range { float t; ULONGLONG at; };
static Range g_range[24];
static int g_rangeAt;
static SRWLOCK g_rangeLock = SRWLOCK_INIT;
float WeaponsTargetRange()
{
    float v[24];
    int n = 0;
    ULONGLONG now = GetTickCount64();
    AcquireSRWLockShared(&g_rangeLock);
    for (const Range& r : g_range)
        if (r.at && now - r.at < 30000) v[n++] = r.t;
    ReleaseSRWLockShared(&g_rangeLock);
    if (n == 0) return 0;
    for (int i = 1; i < n; i++)
        for (int j = i; j > 0 && v[j] < v[j - 1]; j--) { float s = v[j]; v[j] = v[j - 1]; v[j - 1] = s; }
    return v[n / 2];
}
static void NoteRange(const Aim& aim, V3 m, V3 d)
{
    V3 w0 = aim.camPos - m;
    float b = Dot(aim.gameDir, d), denom = 1 - b * b;
    if (denom < 1e-6f) return; /* parallel: no meeting point */
    float t = (b * Dot(d, w0) - Dot(aim.gameDir, w0)) / denom;
    if (!(t > 2 && t < 400)) return;
    AcquireSRWLockExclusive(&g_rangeLock);
    g_range[g_rangeAt++ % 24] = {t, GetTickCount64()};
    ReleaseSRWLockExclusive(&g_rangeLock);
}

/* a kick in the hand per shot (a shotgun's pellets in one frame make one kick) - in both, with both on the gun */
volatile ULONGLONG g_lastKickMs;
static volatile LONG g_kickPellets; /* the last shot's pellets: a shotgun's come several in one frame */
static void Kick(bool both)
{
    static ULONGLONG last;
    ULONGLONG now = GetTickCount64();
    g_lastKickMs = now;
    if (now - last <= 40) { g_kickPellets++; return; }
    g_kickPellets = 1;
    last = now;
    XrHaptic(1, 0.7f, 0.035f);
    if (both) XrHaptic(0, 0.5f, 0.035f);
}

/* The game's recoil lifts each shot above the point it aimed at, the gun's line staying where the hand holds it: a tester
 * saw the shots climb with the gun still. How far, smoothed over the pellets (spread evens out); WeaponsClimb draws the
 * gun that much higher while it fires, and kicks it a little with each shot. Microradians. */
static volatile LONG g_climb;
static float g_climbMost; /* the most it climbed since the last note */
float WeaponsClimb()
{
    ULONGLONG now = GetTickCount64(), at = g_lastKickMs;
    if (!at || now - at > 1500) { g_climb = 0; return 0; }
    float t = (float)(now - at) / 1000.0f;
    float kick = g_kickPellets >= 3 ? 0.07f : 0.045f; /* a shotgun's 4 degrees, any other gun's 2.6 */
    float c = Clampf(g_climb / 1e6f, 0, 0.2f) * expf(-t / 0.15f) + kick * expf(-t / 0.07f);
    if (c > g_climbMost) g_climbMost = c;
    return c;
}

static volatile LONG g_swaySum, g_swayN; /* the game gun's lag behind its aim, taken off the shots (hundredths of a degree) */
static void RealizeDetour(void* manager, uint32_t index, uint32_t type, const uint8_t* transform, uint32_t owner, float s6,
    uint32_t s7, uint8_t s8, float s9, float s10, float s11, uint8_t s12)
{
    Aim aim;
    AcquireSRWLockShared(&g_aimLock);
    aim = g_aim;
    ReleaseSRWLockShared(&g_aimLock);
    bool mine = owner != 0 && (owner == BodyAvatarEntity() || owner == g_heldEntity);
    static volatile LONG logged;
    if (logged < 3 && InterlockedIncrement(&logged) <= 3)
        LOG("shots: a pellet's owner %08x (Helldiver %08x, held %08x): %s", owner, BodyAvatarEntity(), g_heldEntity, mine ? "redirected" : "left alone");
    if (g_cfg.aimFromController && aim.valid && mine && transform && GetTickCount64() - aim.at < 200)
    {
        float t[16];
        memcpy(t, transform, sizeof t);
        /* turned from the game's own aim at the target - the point its camera's ray hits, as far as the recent shots
         * say (the camera's forward until there are some) - onto the gun's ray, so its spread stays its own */
        V3 m = {t[12], t[13], t[14]}, d = Norm(V3{t[4], t[5], t[6]}, aim.gameDir);
        NoteRange(aim, m, d);
        V3 off = m - aim.origin;
        InterlockedExchangeAdd(&g_offBore, (LONG)(Len(off - aim.dir * Dot(off, aim.dir)) * 1000));
        InterlockedIncrement(&g_offBoreN);
        float range = WeaponsTargetRange();
        V3 centre = range > 0 ? Norm(aim.camPos + aim.gameDir * range - m, aim.gameDir) : aim.gameDir;
        float climb = Clampf(asinf(Clampf(d.z, -1, 1)) - asinf(Clampf(centre.z, -1, 1)), -0.2f, 0.2f);
        g_climb = (LONG)((float)g_climb * 0.7f + climb * 1e6f * 0.3f);
        /* The game's gun lags its aim while the aim turns (a weapon's sway, its "ergonomics": 4.5 degrees in a user's log,
         * the gun turned at 76 degrees a second) - and up to 0.33 that lag went onto the controller's ray too: shots "slightly
         * off to the left, not constant". The pellets' mean way off the aim (eased over a shot's pellets and a burst's shots)
         * is the lag; only what each pellet has beyond it - the spread - stays. */
        static V3 sway;
        static ULONGLONG swayAt;
        ULONGLONG nowMs = GetTickCount64();
        V3 dev = d - centre * Dot(d, centre);
        sway = nowMs - swayAt > 400 ? dev : Lerp(sway, dev, 0.25f);
        swayAt = nowMs;
        InterlockedExchangeAdd(&g_swaySum, (LONG)(Len(sway) / kDeg * 100));
        InterlockedIncrement(&g_swayN);
        V3 weapon = Norm(centre + sway, centre);
        Q q = QFromTo(weapon, aim.dir);
        for (int row = 0; row < 3; row++)
        {
            V3 r = QRot(q, {t[row * 4], t[row * 4 + 1], t[row * 4 + 2]});
            t[row * 4] = r.x; t[row * 4 + 1] = r.y; t[row * 4 + 2] = r.z;
        }
        t[12] = aim.origin.x; t[13] = aim.origin.y; t[14] = aim.origin.z;
        InterlockedIncrement(&g_redirected);
        g_realize(manager, index, type, (const uint8_t*)t, owner, s6, s7, s8, s9, s10, s11, s12);
        Kick(aim.bothHands);
        return;
    }
    if (mine) { InterlockedIncrement(&g_passed); Kick(aim.bothHands); }
    g_realize(manager, index, type, transform, owner, s6, s7, s8, s9, s10, s11, s12);
}

void WeaponsStats()
{
    LONG r = InterlockedExchange(&g_redirected, 0), p = InterlockedExchange(&g_passed, 0);
    LONG off = InterlockedExchange(&g_offBore, 0), n = InterlockedExchange(&g_offBoreN, 0);
    if (r || p) LOG("shots: %ld pellets from the gun, %ld left to the game; the target %.1f m along the game's camera ray; the game's own muzzle %.1f cm off the barrel's line",
        r, p, (double)WeaponsTargetRange(), n ? (double)off / n / 10 : 0.0);
    LONG sw = InterlockedExchange(&g_swaySum, 0), swn = InterlockedExchange(&g_swayN, 0);
    if (swn) LOG("shots: the game's gun lagged its aim by %.1f deg on average (taken off the shots)", (double)sw / swn / 100);
    if (g_climbMost > 0) LOG("shots: the drawn gun climbed up to %.1f deg with the recoil", (double)(g_climbMost / kDeg));
    g_climbMost = 0;
}

/* ---- what is in the hand ---- */

/* a number of the held weapon's record, in the game's own tables */
static float LiveNumber(const HfField& field)
{
    HfLiveValue v = {};
    if (g_hf->size < offsetof(HfApi, get_live) + sizeof g_hf->get_live || !g_hf->get_live || !g_hf->get_live(g_mod, (HfRef)g_heldResource, &field, &v)) return 0;
    return (float)v.now.number;
}

const char* WeaponsName(uint64_t resource)
{
    for (const auto& w : kWeapons) if (w.resource == resource) return w.name;
    return "";
}
/* "CQC-19=20, P-4=-5" (hd2vr.ini weapon_tilt): the number after the weapon's designation, the first word of its name */
static float TiltOf(const char* name)
{
    size_t n = strcspn(name, " ");
    for (const char* p = g_cfg.weaponTilt; n && *p;)
    {
        while (*p == ' ' || *p == ',' || *p == ';') p++;
        const char* eq = strchr(p, '=');
        if (!eq) break;
        size_t k = (size_t)(eq - p);
        while (k && p[k - 1] == ' ') k--;
        if (k == n && !_strnicmp(p, name, n)) return Clampf((float)atof(eq + 1), -90, 90);
        p = eq + 1 + strcspn(eq + 1, ",;");
    }
    /* (0.43) the Breaching Hammer stood straight up from the hand: "it holds it too high" */
    if (n == 6 && !_strnicmp(name, "CQC-20", 6)) return 35;
    return 0;
}
bool g_labMelee;
const HeldWeapon& WeaponsHeld()
{
    static HeldWeapon held;
    static uint64_t known;
    static const HeldWeapon none;
    if (g_selection < 1 || g_selection > 3 || !g_heldResource) return none;
    static bool labWas;
    if (known == g_heldResource && labWas == g_labMelee) return held;
    known = g_heldResource;
    labWas = g_labMelee;
    held = HeldWeapon();
    for (const auto& w : kWeapons)
        if (w.resource == g_heldResource) { held.name = w.name; held.melee = (w.flags & W_MELEE) != 0; held.noSight = (w.flags & W_NO_SIGHT) != 0; }
    if (!held.name[0]) held.melee = LiveNumber(HF_FIELD(MeleeWeapon, stamina_cost)) > 0; /* (a mod's, or a newer build's) */
    held.melee |= g_labMelee;
    held.tilt = TiltOf(held.name);
    held.ergonomics = LiveNumber(HF_FIELD(WeaponData, ergonomics));
    return held;
}
void WeaponsEach(void (*each)(uint64_t resource, const char* name, void* user), void* user) { for (const auto& w : kWeapons) each(w.resource, w.name, user); }

/* ---- the held gun's own points ----
 *
 * A weapon's model has joints the game finds by name: "muzzle" (where it fires from), "attach_muzzle", and "sight", which
 * the optic aims along. Its origin is in the hand, and both are well above that: the Liberator's barrel 13 cm, its sight 21 cm.
 * (Up to 0.27 a shot left 12 cm ahead of the hand, at the hand's height, whatever the gun: below every barrel, far below every
 * sight. A tester: the machine gun's "bullets come out extremely low, below the bipod".)
 *
 * The entity's descriptor names its unit (the entity at +8, the unit at +12). The unit hangs on the Helldiver's hand, so its
 * joints' world poses are the gun as drawn this frame. */
uint32_t WeaponsUnitOf(uint32_t entity)
{
    static HfFn_EntityDescriptor descriptorOf;
    static bool asked;
    if (!asked) { asked = true; descriptorOf = hf_fn_EntityDescriptor(g_mod); if (!descriptorOf) LOG("gun: HellForge does not know where entities are described: shots leave by a usual gun's height"); }
    uintptr_t d = descriptorOf ? (uintptr_t)descriptorOf(entity) : 0;
    uint32_t e = 0, u = 0;
    if (!d || g_hf->read(d + 8, &e, 4) || (e & 0x3FFFFF) != (entity & 0x3FFFFF) || g_hf->read(d + 12, &u, 4) || !u) return 0;
    return (g_eng.alive && !(g_eng.alive(u) & 0xFF)) || !g_eng.unitFromHandle(u) ? 0 : u;
}
/* The held gun's flashlight: 0 automatic, 1 on, 2 off; -1: it has none. The game keeps a list of them (its gun, its mode). */
static int Flashlight()
{
    static uintptr_t game;
    if (!game) game = strcmp(g_hf->build_id(), "25480438") ? 1 : g_hf->module_base("game.dll", NULL);
    uintptr_t manager = 0, rows = 0;
    uint32_t n = 0, row[2];
    if (game == 1 || !g_heldEntity || g_hf->read(game + 0x3326910, &manager, 8) || !manager || g_hf->read(manager + 0x10, &n, 4) || n > 64 ||
        g_hf->read(manager + 0x50, &rows, 8) || !rows) return -1;
    for (uint32_t i = 0; i < n; i++)
        if (!g_hf->read(rows + i * 8ull, row, 8) && row[0] == g_heldEntity) return row[1] < 3 ? (int)row[1] : -1;
    return -1;
}
/* Off or automatic, as you have it for all your guns: the gun's own switch pressed (its function 5) until it is. */
void WeaponsFlashlight(bool on)
{
    static uint32_t doneFor;
    static bool doneOn = true;
    static double since;
    static uint32_t held;
    double now = NowSeconds();
    if (held != g_heldEntity) { held = g_heldEntity; since = now; }
    if (!held || now - since < 0.3 || (doneFor == held && doneOn == on)) return;
    doneFor = held;
    doneOn = on;
    static HfFn_WeaponFunctionPress press;
    void* weapons = (void*)hf_global_WeaponDatas(g_mod);
    if (!press) press = hf_fn_WeaponFunctionPress(g_mod);
    if (!press || !weapons) return;
    for (int tries = 0, mode = Flashlight(); tries < 3 && mode >= 0 && (mode == 2) == on; tries++, mode = Flashlight()) press((HfWeaponDatas*)weapons, held, 5);
}
static uint32_t HeldUnit()
{
    static uint32_t forEntity, unit;
    static double retryAt;
    double now = NowSeconds();
    bool good = unit && forEntity == g_heldEntity && (!g_eng.alive || (g_eng.alive(unit) & 0xFF)) && g_eng.unitFromHandle(unit);
    if (good) return unit;
    if (forEntity == g_heldEntity && now < retryAt) return 0;
    forEntity = g_heldEntity;
    retryAt = now + 0.5;
    return unit = WeaponsUnitOf(g_heldEntity);
}

/* The vehicles' map of entities (the VehicleManager +0x38: {entity, index} each, its capacity and its empty key after it). Looked
 * through twice a second: there are a handful. */
bool WeaponsVehicleAt(V3 p, float within, Ride* out)
{
    static uint32_t units[16];
    static bool mechs[16];
    static uint64_t kinds[16];
    static int n;
    static double next;
    double now = NowSeconds();
    if (now >= next)
    {
        next = now + 0.5;
        n = 0;
        uintptr_t m = (uintptr_t)hf_global_VehicleManager(g_mod), entries = 0;
        uint32_t size[2] = {};
        if (m && !g_hf->read(m + 0x38, &entries, 8) && entries && !g_hf->read(m + 0x40, size, 8) && size[0] <= 1024)
            for (uint32_t i = 0; i < size[0] && n < 16; i++)
            {
                uint32_t e = 0;
                if (g_hf->read(entries + 8 * (uintptr_t)i, &e, 4) || e == size[1] || !e) continue;
                uint32_t u = WeaponsUnitOf(e);
                if (!u) continue;
                HfFn_EntityDescriptor descriptorOf = hf_fn_EntityDescriptor(g_mod);
                uint64_t what = 0;
                uintptr_t d = descriptorOf ? (uintptr_t)descriptorOf(e) : 0;
                if (d) g_hf->read(d, &what, 8);
                kinds[n] = what;
                mechs[n] = what == 0x79E4B3D2DA5E45E3ull || what == 0xC2D449ECF7FACAB1ull || what == 0x7B2326F6FD9C8069ull || what == 0x35DBF54F016F3624ull; /* EXO-45, 49, 51, 55 */
                units[n++] = u;
            }
    }
    float best = within;
    for (int i = 0; i < n; i++)
    {
        float w[16];
        if ((g_eng.alive && !(g_eng.alive(units[i]) & 0xFF)) || !g_eng.unitFromHandle(units[i])) continue;
        const float* m = g_eng.worldPose(units[i], 0);
        if (!m || g_hf->read((uintptr_t)m, w, sizeof w)) continue;
        float d = sqrtf((w[12] - p.x) * (w[12] - p.x) + (w[13] - p.y) * (w[13] - p.y));
        if (!(d < best) || fabsf(w[14] - p.z) > 5) continue;
        best = d;
        out->unit = units[i];
        out->mech = mechs[i];
        out->kind = kinds[i];
        out->at = {w[12], w[13], w[14]};
        out->rot = MNormRows({{{w[0], w[1], w[2]}, {w[4], w[5], w[6]}, {w[8], w[9], w[10]}}});
    }
    return best < within;
}

/* (0.44) The held gun's magazine joint: attach_mag (67 of the 128 guns in the game's files; others have none of that name) */
bool WeaponsMagNode(uint32_t* unit, int* node, int* parent)
{
    if (g_selection < 1 || g_selection > 3 || !g_heldEntity || !g_eng.hasNode || !g_eng.node || !g_eng.parent || !g_eng.nodeCount) return false;
    uint32_t u = HeldUnit();
    if (!u) return false;
    static uint32_t known;
    static int n = -1, p = -1;
    if (u != known)
    {
        known = u;
        uint32_t id = IdString32("attach_mag");
        n = (g_eng.hasNode(u, id) & 0xFF) ? (int)g_eng.node(u, id) : -1;
        uint32_t q = n >= 0 ? g_eng.parent(u, n) : 0xFFFFFFFFu;
        int count = (int)g_eng.nodeCount(u);
        p = q == 0xFFFFFFFFu || (int)q >= count || (int)q == n ? -1 : (int)q;
        if (n >= count) n = -1;
        if (n >= 0 && p >= 0) LOG("weapons: the held gun's magazine: attach_mag, node %d under %d (of %d)", n, p, count);
        else LOG("weapons: the held gun has no magazine joint by that name: reloaded by hand at the place under its grip, nothing drawn in the hand");
    }
    *unit = u;
    *node = n;
    *parent = p;
    return n >= 0 && p >= 0;
}

bool WeaponsGunPoints(GunPoints* out)
{
    *out = GunPoints();
    if (g_selection < 1 || g_selection > 3 || !g_heldEntity || !g_eng.hasNode || !g_eng.node || !g_eng.worldPose || !g_eng.unitFromHandle) return false;
    uint32_t unit = HeldUnit();
    if (!unit) return false;
    /* Every gun's joints are in the game's files (all 193 read): most have one barrel's end, those with several number or side them -
     * the middle of them is the barrel then. Two (the laser and the quasar cannon) have no sight of their own, but the optic's place:
     * an optic's line is 3 cm over that. Where the game puts the left wrist has a name nobody knows, only its hash. */
    static uint32_t known;
    static int muzzles[17], muzzleN, sight, optic, left, mag;
    static const char* muzzleName;
    if (unit != known)
    {
        known = unit;
        muzzleN = 0;
        muzzleName = "no muzzle";
        auto find = [&](uint32_t id) { return (g_eng.hasNode(unit, id) & 0xFF) ? (int)g_eng.node(unit, id) : -1; };
        static const char* kOne[] = {"muzzle", "attach_muzzle"};
        for (auto name : kOne)
            if (!muzzleN && (muzzles[0] = find(IdString32(name))) >= 0) { muzzleN = 1; muzzleName = name; }
        static const char* kMany[] = {"attach_muzzle_left", "attach_muzzle_right", "attach_muzzle_upper", "attach_muzzle_lower"};
        if (!muzzleN)
        {
            for (auto name : kMany) if ((muzzles[muzzleN] = find(IdString32(name))) >= 0) muzzleN++;
            for (int i = 1; i <= 16 && muzzleN < 16; i++)
            {
                char two[16], one[16];
                snprintf(two, sizeof two, "muzzle_%02d", i);
                snprintf(one, sizeof one, "muzzle_%d", i);
                if ((muzzles[muzzleN] = find(IdString32(two))) >= 0 || (i < 10 && (muzzles[muzzleN] = find(IdString32(one))) >= 0)) muzzleN++;
            }
            if (muzzleN) muzzleName = "several muzzles";
        }
        sight = find(IdString32("sight"));
        optic = find(IdString32("attach_optic"));
        left = find(0x67C94E4Bu);
        mag = find(IdString32("attach_mag"));
    }
    auto at = [&](int node, V3* p, M3* rot) {
        const float* m = node >= 0 ? g_eng.worldPose(unit, node) : NULL;
        float w[16];
        if (!m || g_hf->read((uintptr_t)m, w, sizeof w) || !(fabsf(w[12]) < 1e6f)) return false;
        *p = {w[12], w[13], w[14]};
        if (rot) *rot = MNormRows({{{w[0], w[1], w[2]}, {w[4], w[5], w[6]}, {w[8], w[9], w[10]}}});
        return true;
    };
    out->name = muzzleName;
    out->unit = unit;
    if (!at(0, &out->root, &out->rot)) return false;
    out->fwd = out->rot.r[1];
    out->haveRoot = true;
    V3 sum = {0, 0, 0}, p;
    int n = 0;
    for (int i = 0; i < muzzleN; i++) if (at(muzzles[i], &p, NULL)) { sum = sum + p; n++; }
    out->haveMuzzle = n > 0;
    if (n) out->muzzle = sum * (1.0f / (float)n);
    bool real = !WeaponsHeld().noSight; /* (else shots go along the barrel: up to 0.37.1 they went up to 14 cm left and 25 high of it) */
    out->haveSight = real && at(sight, &out->sight, NULL);
    if (real && !out->haveSight && at(optic, &p, NULL)) { out->sight = p + out->rot.r[2] * 0.03f; out->haveSight = true; }
    M3 rot;
    auto inGun = [&](V3 w) { V3 d = w - out->root; return V3{Dot(d, out->rot.r[0]), Dot(d, out->rot.r[1]), Dot(d, out->rot.r[2])}; };
    if (at(left, &p, &rot)) { out->left = inGun(p); out->leftRot = MMul(rot, MT(out->rot)); out->haveLeft = Len(out->left) < 1.0f; } /* (the Stun Lance's is its tail, 1.1 m down) */
    if (at(mag, &p, NULL)) { out->mag = inGun(p); out->haveMag = Len(out->mag) < 0.8f; }
    return out->haveMuzzle;
}

/* The held weapon's ammunition, for the gun's counter and the arm pad, from its component's live rows. Each of the three kinds
 * keeps a count of its instances, an entity descriptor for each (the entity at +8) and a live row for each:
 *   magazines   12 bytes: spare magazines, rounds
 *   rounds      (loaded one by one, or by clips) 20 bytes: spare rounds first
 *   heat        12 bytes: spare heatsinks, the heat (float), overheated
 * Read memory only (no game calls): a stale row can only show a wrong number.
 * A weapon with none of them (one shot, or fed by a backpack) has no counter. */
struct Table { uintptr_t count, descriptors, live; uint32_t rowSize; const char* name; };
static int RowOf(uintptr_t base, const Table& t, uint32_t want, uint32_t* cachedEntity, uint32_t* cachedAt, uintptr_t* row)
{
    uintptr_t descriptors = 0, live = 0;
    uint32_t count = 0;
    if (!base || g_hf->read(base + t.count, &count, 4) || g_hf->read(base + t.descriptors, &descriptors, 8) || g_hf->read(base + t.live, &live, 8) || !descriptors ||
        !live || count == 0 || count > 4096) return -1;
    auto entityAt = [&](uint32_t i) -> uint32_t {
        uintptr_t d = 0;
        uint32_t e = 0;
        if (g_hf->read(descriptors + 8 * (uintptr_t)i, &d, 8) || !d || g_hf->read(d + 8, &e, 4)) return 0xFFFFFFFFu;
        return e & 0x3FFFFF;
    };
    if (*cachedEntity != want || *cachedAt >= count || entityAt(*cachedAt) != want)
    {
        *cachedEntity = 0;
        for (uint32_t i = 0; i < count && !*cachedEntity; i++)
            if (entityAt(i) == want) { *cachedEntity = want; *cachedAt = i; }
        if (!*cachedEntity) return 0;
    }
    *row = live + t.rowSize * (uintptr_t)*cachedAt;
    return 1;
}
bool WeaponsHeldAmmo(Ammo* out)
{
    memset(out, 0, sizeof *out);
    if (g_selection < 1 || g_selection > 3 || !g_heldEntity) return false;
    static const Table kTables[4] = {{}, {0, 0x38, 0x50, 12, "magazines"}, {0x18, 0x40, 0x58, 20, "rounds"}, {0x18, 0x40, 0x58, 12, "heat"}};
    static uint32_t entity[4], at[4], kindFor, lost;
    static int kind;
    static double lostAt;
    static uint64_t capFor;
    static float cap;
    uint32_t want = g_heldEntity & 0x3FFFFF;
    uintptr_t bases[4] = {0, (uintptr_t)hf_global_WeaponMagazines(g_mod), (uintptr_t)hf_global_WeaponRoundsManager(g_mod), (uintptr_t)hf_global_WeaponHeats(g_mod)};
    uintptr_t row = 0;
    if (want == lost && NowSeconds() - lostAt < 2) return false;
    if (kindFor != want || RowOf(bases[kind], kTables[kind], want, &entity[kind], &at[kind], &row) <= 0)
    {
        kindFor = 0;
        for (kind = AMMO_MAGAZINE; kind <= AMMO_HEAT; kind++) /* (in the order the game's own resupply asks) */
            if (RowOf(bases[kind], kTables[kind], want, &entity[kind], &at[kind], &row) > 0) break;
        if (kind > AMMO_HEAT) kind = AMMO_NONE;
        static int logs;
        if (kind == AMMO_NONE)
        {
            lost = want;
            lostAt = NowSeconds();
            if (logs++ < 20) LOG("ammo: the held weapon (entity %08x, resource %016llx) counts no magazines, rounds or heat", g_heldEntity, (unsigned long long)g_heldResource);
            return false;
        }
        kindFor = want;
        if (logs++ < 60) LOG("ammo: the held weapon (entity %08x, resource %016llx) counts its %s", g_heldEntity, (unsigned long long)g_heldResource, kTables[kind].name);
    }
    if (capFor != (g_heldResource ^ want ^ (uint64_t)kind << 32))
    {
        capFor = g_heldResource ^ want ^ (uint64_t)kind << 32;
        /* a magazine's from the game itself: an attachment changes it (the record says 30 for a Liberator with 45) */
        HfFn_MagazineCapacity capacity = kind == AMMO_MAGAZINE ? hf_fn_MagazineCapacity(g_mod) : NULL;
        cap = capacity ? (float)capacity(NULL, g_heldEntity) : kind == AMMO_MAGAZINE ? LiveNumber(HF_FIELD(WeaponMagazine, capacity)) : kind == AMMO_ROUNDS ? LiveNumber(HF_FIELD(WeaponRounds, feed_capacity_1)) : LiveNumber(HF_FIELD(WeaponHeat, capacity));
    }
    uint32_t r[5] = {};
    if (g_hf->read(row, r, kTables[kind].rowSize)) return false;
    out->kind = kind;
    out->spare = (int)r[0];
    if (out->spare < 0 || out->spare > 9999) return false;
    if (kind == AMMO_MAGAZINE)
    {
        out->rounds = (int)r[1];
        out->capacity = cap >= (float)out->rounds && cap < 10000 ? (int)cap : 0;
    }
    else if (kind == AMMO_ROUNDS)
    {
        /* What is loaded: the third word (the Senator, 0.32 logs: spare 32, then 0 6 0 1 - the 6 counting down shot by
         * shot, and 6 again after a reload; 0.32 read the second word and showed it empty). A count, or a float as those
         * are. The log shows the row as it changes. */
        float f;
        memcpy(&f, &r[2], 4);
        out->rounds = r[2] <= 999 ? (int)r[2] : f >= 0 && f <= 999 ? (int)lroundf(f) : -1;
        out->capacity = (int)cap;
        static uint32_t last[5];
        static int logs;
        if (memcmp(r, last, sizeof last) && logs++ < 80)
            LOG("ammo: rounds: spare %u, then %08x %08x %08x %08x; feed 1 holds %.0f", r[0], r[1], r[2], r[3], r[4], (double)cap);
        memcpy(last, r, sizeof last);
    }
    else
    {
        memcpy(&out->heat, &r[1], 4);
        out->locked = (r[2] & 0xFF) != 0;
        if (!(out->heat >= 0) || out->heat > 1e6f) return false;
        out->heat = cap > 0 ? out->heat / cap : 0;
    }
    return kind == AMMO_HEAT || (out->rounds >= 0 && out->rounds <= 9999);
}

/* The local Helldiver's health and the mission's countdown, for the arm pad (0.18). HealthManager: its indexes counted
 * at +0x1020, a descriptor pointer per index at +0x1048 (the entity at +8), the records at +0x1058 (0x1B8 each: health
 * i32 at +0x14), the ext records at +0x1060 (0x1C each: the maximum at +0x14). HiveMindManager: the mission's timers
 * counted at +0x67C, the countdown's seconds left at +0x51948. Memory reads only; the index is kept while its descriptor
 * still names the Helldiver. */
bool VitalsHealth(uint32_t avatar, int* health, int* maximum)
{
    HfHealthManager* hm = hf_global_HealthManager(g_mod);
    uintptr_t base = (uintptr_t)hm, descriptors = 0, records = 0, ext = 0;
    uint32_t count = 0;
    if (!hm || !avatar || g_hf->read(base + 0x1020, &count, 4) || g_hf->read(base + 0x1048, &descriptors, 8) || g_hf->read(base + 0x1058, &records, 8) ||
        g_hf->read(base + 0x1060, &ext, 8) || !descriptors || !records || !ext || count == 0 || count > 65536)
        return false;
    uint32_t want = avatar & 0x3FFFFF;
    auto entityAt = [&](uint32_t i) -> uint32_t {
        uintptr_t d = 0;
        uint32_t e = 0;
        if (g_hf->read(descriptors + 8 * (uintptr_t)i, &d, 8) || !d || g_hf->read(d + 8, &e, 4)) return 0xFFFFFFFFu;
        return e & 0x3FFFFF;
    };
    static uint32_t at = 0xFFFFFFFFu;
    static double missedAt = -10;
    if (at >= count || entityAt(at) != want)
    {
        at = 0xFFFFFFFFu;
        if (NowSeconds() - missedAt < 2) return false;
        for (uint32_t i = 0; i < count; i++)
            if (entityAt(i) == want) { at = i; break; }
        if (at == 0xFFFFFFFFu) { missedAt = NowSeconds(); return false; }
        static int logs;
        if (logs++ < 6) LOG("vitals: the Helldiver's health is record %u of %u", at, count);
    }
    int32_t h = 0, m = 0;
    if (g_hf->read(records + 0x1B8 * (uintptr_t)at + 0x14, &h, 4) || g_hf->read(ext + 0x1C * (uintptr_t)at + 0x14, &m, 4) || m <= 0 || m > 100000 ||
        h < 0 || h > m * 4)
        return false;
    *health = h;
    *maximum = m;
    return true;
}

bool VitalsMissionLeft(float* seconds)
{
    HfHiveMindManager* hv = hf_global_HiveMindManager(g_mod);
    uint32_t timers = 0;
    float left = 0;
    if (!hv || g_hf->read((uintptr_t)hv + 0x67C, &timers, 4) || timers == 0 || timers > 16 || g_hf->read((uintptr_t)hv + 0x51948, &left, 4) ||
        !(left >= 0) || left > 4 * 3600)
        return false;
    *seconds = left;
    return true;
}

/* ---- the guns' green laser ----
 * While a Helldiver aims the game has two effects at the muzzle: the beam and its glow (the same two for every gun tried). They go
 * through the engine's list of effects to make and to end; switched off, they are ended in the frame they are made. */
typedef uint32_t(__fastcall* MakeEffectFn)(void* world, uint64_t effect, const float* pose, uint64_t a, uint64_t b);
typedef void(__fastcall* EndEffectFn)(void* world, uint32_t id);
static MakeEffectFn g_makeEffect;
static EndEffectFn g_endEffect;
static uint32_t __fastcall MakeEffect(void* world, uint64_t effect, const float* pose, uint64_t a, uint64_t b)
{
    uint32_t id = g_makeEffect(world, effect, pose, a, b);
    if ((g_cfg.laser != LASER_GAME || g_cfg.aimWithView) && (effect == 0x5EA970D043FB1308ull || effect == 0xB0F3EB0673CDC44Dull)) g_endEffect(world, id);
    return id;
}
/* (one that is there already goes as the Helldiver next aims) */
static void HookLaser(HfMod* mod)
{
    uintptr_t exe = strcmp(g_hf->build_id(), "25480438") ? 0 : g_hf->module_base("helldivers2.exe", NULL);
    uint32_t make = 0, end = 0; /* (their first bytes) */
    if (!exe || g_hf->read(exe + 0x337D60, &make, 4) || g_hf->read(exe + 0x3380C0, &end, 4) || make != 0x245C8948 || end != 0x40818D4C)
    { LOG("laser: the engine's effects are elsewhere in this build: the game's laser stays on"); return; }
    g_endEffect = (EndEffectFn)(exe + 0x3380C0);
    if (g_hf->hook_ex(mod, exe + 0x337D60, (void*)MakeEffect, (void**)&g_makeEffect, 0)) LOG("laser: the engine's effects could not be hooked: the game's laser stays on");
}

void WeaponsInstall(HfMod* mod)
{
    HookLaser(mod);
    if (hf_hook_RealizePellet(mod, RealizeDetour, &g_realize, 0))
        LOG("shots: RealizePellet could not be hooked; shots follow the game's aim");
    else
        LOG("shots: pellets leave from the right controller");
}
