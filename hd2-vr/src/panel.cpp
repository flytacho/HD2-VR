/* The arm pad (left forearm): in a mission the mission's map, elsewhere a radar of the moving things around the
 * Helldiver; the frame rate on top. Drawn on the CPU into 640x400 RGBA and shown by xr.cpp as a quad layer lying on
 * the forearm (or held up in front of you with the left trigger).
 *
 * The map is drawn from the level generator's own lists, not from the game's map screen (0.11 held the game's map key
 * and cut its corner out of the frame: the weapon went down and the head's turns moved the map instead of the camera).
 * HellForge says where the lists are (generation_capacity). The important locations: 0x108 bytes each, x and y at +0xA4
 * in the generator's metres (0..2048, the level's middle at 1024), their kind at +0xDC; the playable radius at the
 * level +0x2D70 (in 1024 m). */
#include "common.h"
#include "draw.h"

static const int W = kPanelPxW, H = kPanelPxH; /* landscape: along the forearm */
static uint32_t g_px[W * H];
static Canvas g_canvas = {g_px, W, H};

struct Blip { float x, y; };
static Blip g_dots[256];
static int g_dotCount;
static double g_nextRadar, g_nextDraw;

static char g_status[64], g_ammo[32];
void PanelSetStatus(const char* text)
{
    strncpy(g_status, text, sizeof g_status - 1);
    g_status[sizeof g_status - 1] = 0;
}
void PanelSetAmmo(const char* text)
{
    strncpy(g_ammo, text, sizeof g_ammo - 1);
    g_ammo[sizeof g_ammo - 1] = 0;
}
/* the top line: the frame rate on the left, the held weapon's ammunition on the right, bigger */
static void TopLine(Canvas& c, int statusScale)
{
    if (g_status[0]) Text(c, 14, 10, g_status, statusScale, RGBA(200, 230, 210, 255));
    if (g_ammo[0]) Text(c, W - 14 - TextWidth(g_ammo, 3), 8, g_ammo, 3, RGBA(255, 232, 150, 255));
}

/* In a mission, the left column beside the map (0.18): your health as a bar and numbers, and the mission's time left. */
static int g_hp = -1, g_hpMax = -1;
static float g_missionLeft = -1;
void PanelSetVitals(int health, int maximum, float missionLeft)
{
    g_hp = health;
    g_hpMax = maximum;
    g_missionLeft = missionLeft;
}
static void Vitals(Canvas& c)
{
    int y = 60;
    if (g_hpMax > 0 && g_hp >= 0 && g_cfg.hud == HUD_GAME) /* (the HUD in VR has the game's own bar) */
    {
        float f = Clampf((float)g_hp / (float)g_hpMax, 0, 1);
        uint32_t col = f > 0.6f ? RGBA(110, 220, 120, 255) : f > 0.3f ? RGBA(240, 200, 60, 255) : RGBA(240, 80, 60, 255);
        Text(c, 14, y, "HP", 2, RGBA(200, 230, 210, 255));
        Fill(c, 14, y + 22, 134, y + 40, RGBA(20, 26, 28, 230));
        Fill(c, 16, y + 24, 16 + (int)(116 * f), y + 38, col);
        char t[24];
        snprintf(t, sizeof t, "%d/%d", g_hp, g_hpMax);
        Text(c, 14, y + 46, t, 2, col);
        y += 80;
    }
    if (g_missionLeft >= 0)
    {
        int s = (int)g_missionLeft;
        char t[24];
        snprintf(t, sizeof t, "%d:%02d", s / 60, s % 60);
        Text(c, 14, y, "TIME", 2, RGBA(200, 230, 210, 255));
        Text(c, 14, y + 22, t, 3, s < 300 ? RGBA(240, 120, 80, 255) : RGBA(230, 236, 232, 255));
        y += 70;
    }
    /* your kills this mission, and the combo: going on now (yellow), or the best one */
    int kills, best;
    HudKillStats(&kills, &best);
    if (kills > 0 && y < H - 90)
    {
        char t[24];
        float left;
        int now = HudCombo(&left);
        snprintf(t, sizeof t, "%d", kills);
        Text(c, 14, y, "KILLS", 2, RGBA(200, 230, 210, 255));
        Text(c, 14, y + 22, t, 3, RGBA(230, 236, 232, 255));
        if (now >= 2 || best >= 2)
        {
            snprintf(t, sizeof t, "%s X%d", now >= 2 ? "COMBO" : "BEST", now >= 2 ? now : best);
            Text(c, 14, y + 52, t, 2, now >= 2 ? RGBA(255, 228, 0, 255) : RGBA(170, 182, 188, 255));
        }
    }
}

/* The moving things within range of me (world): their offsets, x east and y north, in metres. */
static void ScanMovers(V3 me, float range)
{
    g_dotCount = 0;
    HfMotionManager* m = hf_global_MotionManager(g_mod);
    if (!m) return;
    uintptr_t mm = (uintptr_t)m, descriptors = 0, positions = 0;
    uint32_t count = 0;
    if (g_hf->read(mm + 0x4880, &count, 4) || g_hf->read(mm + 0x48B8, &descriptors, 8) || g_hf->read(mm + 0x48D0, &positions, 8) ||
        !descriptors || !positions || count > 65536) return;
    for (uint32_t i = 0; i < count && g_dotCount < 256; i++)
    {
        uintptr_t d = 0;
        uint32_t entity = 0, flags = 0;
        float p[3];
        if (g_hf->read(descriptors + 8 * (uintptr_t)i, &d, 8) || !d || g_hf->read(d + 8, &entity, 4) || g_hf->read(d + 0x14, &flags, 4)) continue;
        if (!(flags & 1) || entity == g_avatar.entity || g_hf->read(positions + 0xA4 * (uintptr_t)i, p, sizeof p)) continue;
        float dx = p[0] - me.x, dy = p[1] - me.y;
        if (dx * dx + dy * dy > range * range || dx * dx + dy * dy < 0.25f) continue;
        g_dots[g_dotCount++] = {dx, dy};
    }
}

/* ---- the radar (out of missions): around me, my view up ---- */

static void DrawRadar(float heading)
{
    Canvas& c = g_canvas;
    Clear(c, RGBA(0, 0, 0, 0));
    const float cx = W * 0.5f, cy = H * 0.5f + 14, R = 176;
    for (int y = (int)(cy - R); y <= (int)(cy + R); y++)
        for (int x = (int)(cx - R); x <= (int)(cx + R); x++)
        {
            float d = sqrtf((x - cx) * (x - cx) + (y - cy) * (y - cy)) / R;
            if (d > 1) continue;
            /* darker towards the edge, a soft rim instead of a drawn line */
            int a = d > 0.96f ? (int)(225 * (1 - d) / 0.04f) : 225;
            Put(c, x, y, RGBA((int)(8 + 10 * (1 - d)), (int)(20 + 26 * (1 - d)), (int)(14 + 14 * (1 - d)), a));
        }
    float fx = cosf(heading), fy = sinf(heading);
    for (int i = 0; i < g_dotCount; i++)
    {
        float right = g_dots[i].x * fy - g_dots[i].y * fx, fwd = g_dots[i].x * fx + g_dots[i].y * fy;
        Disc(c, cx + right / g_cfg.radarRange * R, cy - fwd / g_cfg.radarRange * R, 6, RGBA(255, 70, 50, 255));
    }
    Triangle(c, cx, cy - 12, cx - 9, cy + 9, cx + 9, cy + 9, RGBA(80, 255, 120, 255));
    TopLine(c, 3);
}

/* ---- the mission's map ---- */

enum { MK_OTHER, MK_OBJECTIVE, MK_OBJECTIVE_SITE, MK_EXTRACTION, MK_OUTPOST, MK_POI, MK_POI2, MK_MINOR };
struct MapPoint { float x, y; int kind; };   /* world metres (x east, y north) */
static MapPoint g_pts[256];
static int g_ptCount;
static float g_radius;                       /* the playable radius, metres */
static bool g_visited[256];                  /* a place you have been to (within 25 m): checked off on the map */
static bool g_done[256];                     /* an objective the game no longer has as active: done */
static float g_road[4096][2];                /* the road network's points (world metres) */
static int g_roadCount;
static uintptr_t g_block;                    /* the generation block the points came from */
static double g_nextRead, g_nextObjectives;
static float g_sign[2] = {1, 1};             /* generator to world: (g - 1024) times these */
static uint32_t g_mapPx[W * H];              /* the map without me and the movers (drawn when the points change) */
static bool g_mapDrawn;
/* Held up in front of you: the map in the middle, what it shows beside it. On the forearm (0.42) a plate of its own, its back solid, the map
 * at its elbow end as big as it goes, the time, your kills and the rounds at the hand's - where you look first with the arm up. */
static bool g_front;
static float kMapCx = 196, kMapCy = H * 0.5f, kMapR = 182;
static void Layout(bool front)
{
    if (front == g_front && kMapR > 1) return;
    g_front = front;
    if (front) { kMapCx = W * 0.5f; kMapCy = H * 0.5f + 16; kMapR = 168; }
    else { kMapCx = 196; kMapCy = H * 0.5f; kMapR = 182; }
}
static void Plate(Canvas& c)
{
    /* a dark plate, its corners cut as the Helldivers' gear has them, a thin light edge */
    const int cut = 26;
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++)
        {
            int in = x < W - 1 - x ? x : W - 1 - x, down = y < H - 1 - y ? y : H - 1 - y, corner = in + down - cut;
            int d = in < down ? in : down;
            if (corner < d) d = corner;
            if (d < 0) continue;
            Put(c, x, y, d < 3 ? RGBA(120, 134, 128, 255) : RGBA(12 + y / 40, 18 + y / 40, 18 + y / 40, 255));
        }
    Fill(c, 396, 26, 399, H - 26, RGBA(255, 228, 0, 170));
}

/* The kind of an important location (+0xDC), as two lab missions showed them: 7 the main objective, 8 its other sites,
 * 6 the extraction, 3 enemy outposts, 10 points of interest (+0xD4 tells two sorts apart; one matched the "?" on the
 * game's compass), 0 the minor places around the others. */
static int KindOf(uint32_t code, uint32_t sub)
{
    switch (code)
    {
    case 7: return MK_OBJECTIVE;
    case 8: return MK_OBJECTIVE_SITE;
    case 6: return MK_EXTRACTION;
    case 3: return MK_OUTPOST;
    case 10: return sub == 0x65bf7446u ? MK_POI : MK_POI2;
    case 0: return MK_MINOR;
    default: return MK_OTHER;
    }
}

static bool ReadMap()
{
    HfGame* game = hf_global_Game(g_mod);
    uintptr_t lg = 0, block = 0;
    float radius = 0;
    if (!game || g_hf->read((uintptr_t)game + 0xAE288, &lg, 8) || !lg || g_hf->read(lg + 0x2C8, &block, 8) || !block ||
        g_hf->read(lg + 0x2D70, &radius, 4) || radius <= 0.05f || radius > 1.5f) return false;
    if (g_hf->size < offsetof(HfApi, generation_capacity) + sizeof(void*) || !g_hf->generation_capacity) return false;
    HfGenerationCapacity have = {};
    have.size = sizeof have;
    if (g_hf->generation_capacity(g_mod, NULL, &have) || have.size < offsetof(HfGenerationCapacity, regions) + sizeof have.regions) return false;
    uint32_t at = have.regions[HF_GEN_IMPORTANT].at, n = have.regions[HF_GEN_IMPORTANT].places;
    if (!at || !n || n > 1024) return false;
    static uint8_t rec[0x108];
    int count = 0;
    for (uint32_t i = 0; i < n && count < 256; i++)
    {
        if (g_hf->read(block + at + (uintptr_t)i * 0x108, rec, sizeof rec)) break;
        float x, y;
        uint32_t code, sub;
        memcpy(&x, rec + 0xA4, 4);
        memcpy(&y, rec + 0xA8, 4);
        memcpy(&code, rec + 0xDC, 4);
        memcpy(&sub, rec + 0xD4, 4);
        if (!(x > 1 && x < 2047 && y > 1 && y < 2047)) { if (x == 0 && y == 0) break; continue; }
        g_pts[count++] = {(x - 1024) * g_sign[0], (y - 1024) * g_sign[1], KindOf(code, sub)};
    }
    bool changed = block != g_block || count != g_ptCount || fabsf(radius * 1024 - g_radius) > 0.5f;
    if (block != g_block) { memset(g_visited, 0, sizeof g_visited); memset(g_done, 0, sizeof g_done); }
    /* the roads: the route graph's points, 8 bytes each (x, y in the generator's metres) */
    if (changed)
    {
        g_roadCount = 0;
        uint32_t ra = have.regions[HF_GEN_ROUTE_POINTS].at, rn = have.regions[HF_GEN_ROUTE_POINTS].places;
        static float pts[2048][2];
        for (uint32_t i = 0; ra && i < rn && i < 65536 && g_roadCount < 4096; i += 2048)
        {
            uint32_t k = rn - i < 2048 ? rn - i : 2048;
            if (g_hf->read(block + ra + (uintptr_t)i * 8, pts, k * 8)) break;
            for (uint32_t j = 0; j < k && g_roadCount < 4096; j++)
                if (pts[j][0] > 1 && pts[j][0] < 2047 && pts[j][1] > 1 && pts[j][1] < 2047)
                { g_road[g_roadCount][0] = (pts[j][0] - 1024) * g_sign[0]; g_road[g_roadCount][1] = (pts[j][1] - 1024) * g_sign[1]; g_roadCount++; }
        }
    }
    g_ptCount = count;
    g_radius = radius * 1024;
    g_block = block;
    if (changed)
    {
        g_mapDrawn = false;
        int kinds[8] = {};
        for (int i = 0; i < count; i++) kinds[g_pts[i].kind]++;
        LOG("map: %d places on a map of %.0f m radius: %d objectives, %d extraction, %d outposts, %d points of interest, %d minor, %d other; %d road points",
            count, (double)g_radius, kinds[MK_OBJECTIVE] + kinds[MK_OBJECTIVE_SITE], kinds[MK_EXTRACTION], kinds[MK_OUTPOST],
            kinds[MK_POI] + kinds[MK_POI2], kinds[MK_MINOR], kinds[MK_OTHER], g_roadCount);
    }
    return count > 0;
}

static void MapToPx(float x, float y, float* px, float* py)
{
    float s = kMapR / (g_radius > 10 ? g_radius : 300);
    *px = kMapCx + x * s;
    *py = kMapCy - y * s;
}

static void Diamond(Canvas& c, float x, float y, float r, uint32_t v)
{
    float p[8] = {x, y - r, x + r, y, x, y + r, x - r, y};
    Poly(c, p, 4, v);
}

/* ---- the places, marked as the game's own map marks them ----
 * The main objective a gold diamond with an exclamation mark, its other sites smaller gold diamonds; the extraction a
 * green ring with the Pelican's chevron; enemy outposts red diamonds with a skull; points of interest the game's
 * unknown-signal question mark. Each on a black outline, so it stands off the ground. (Drawn: the game's own icon
 * textures are in its packed data, out of the mod's reach for now.) */
static const uint32_t kGold = RGBA(255, 206, 40, 255), kExtract = RGBA(86, 232, 120, 255), kEnemy = RGBA(232, 58, 42, 255),
    kInk = RGBA(10, 12, 12, 255), kOutline = RGBA(0, 0, 0, 210);

static void CenteredText(Canvas& c, float x, float y, const char* s, int scale, uint32_t v)
{
    Text(c, (int)lroundf(x - TextWidth(s, scale) * 0.5f), (int)lroundf(y - 3.5f * scale), s, scale, v);
}

static void Skull(Canvas& c, float x, float y, float r, uint32_t bone, uint32_t hole)
{
    Disc(c, x, y - r * 0.2f, r, bone);                                                           /* the cranium */
    Fill(c, (int)(x - r * 0.55f), (int)(y + r * 0.35f), (int)(x + r * 0.55f) + 1, (int)(y + r * 1.1f), bone); /* the jaw */
    Disc(c, x - r * 0.42f, y - r * 0.15f, r * 0.32f, hole);                                      /* the eyes */
    Disc(c, x + r * 0.42f, y - r * 0.15f, r * 0.32f, hole);
    for (int k = -1; k <= 1; k += 2) Fill(c, (int)(x + k * r * 0.2f), (int)(y + r * 0.7f), (int)(x + k * r * 0.2f) + 1, (int)(y + r * 1.1f), hole);
}

static void Chevron(Canvas& c, float x, float y, float r, uint32_t v, uint32_t back)
{
    Triangle(c, x, y - r, x - r, y + r * 0.6f, x + r, y + r * 0.6f, v);
    Triangle(c, x, y - r * 0.15f, x - r * 0.6f, y + r * 0.65f, x + r * 0.6f, y + r * 0.65f, back);
}

static void PlaceIcon(Canvas& c, int kind, float x, float y, float size)
{
    float s = size;
    switch (kind)
    {
    case MK_OBJECTIVE:
        Diamond(c, x, y, 15 * s, kOutline); Diamond(c, x, y, 12.5f * s, kGold);
        CenteredText(c, x, y + 0.5f, "!", s > 0.8f ? 2 : 1, kInk);
        break;
    case MK_OBJECTIVE_SITE: Diamond(c, x, y, 10 * s, kOutline); Diamond(c, x, y, 8 * s, kGold); Disc(c, x, y, 2.2f * s, kInk); break;
    case MK_EXTRACTION:
        Disc(c, x, y, 12.5f * s, kOutline); Disc(c, x, y, 10.5f * s, kExtract); Disc(c, x, y, 7.5f * s, RGBA(12, 44, 22, 255));
        Chevron(c, x, y, 5 * s, kExtract, RGBA(12, 44, 22, 255));
        break;
    case MK_OUTPOST: Diamond(c, x, y, 13 * s, kOutline); Diamond(c, x, y, 11 * s, kEnemy); Skull(c, x, y, 4.6f * s, RGBA(250, 240, 230, 255), kEnemy); break;
    case MK_POI:
        Disc(c, x, y, 10 * s, kOutline); Disc(c, x, y, 8.5f * s, RGBA(36, 44, 48, 245));
        CenteredText(c, x, y, "?", s > 0.8f ? 2 : 1, RGBA(240, 244, 246, 255));
        break;
    case MK_POI2: Disc(c, x, y, 6.5f * s, kOutline); Disc(c, x, y, 5 * s, RGBA(36, 44, 48, 245)); CenteredText(c, x, y, "?", 1, RGBA(200, 210, 220, 255)); break;
    default: Disc(c, x, y, 2.2f * s, RGBA(150, 160, 150, 170)); break;
    }
}

static void DrawMapBase()
{
    Canvas c = {g_mapPx, W, H};
    Clear(c, RGBA(0, 0, 0, 0));
    if (!g_front) Plate(c);
    /* the playable area: a dark disc, lighter towards the middle, a faint grid every 100 m */
    float s = kMapR / (g_radius > 10 ? g_radius : 300);
    for (int y = (int)(kMapCy - kMapR - 2); y <= (int)(kMapCy + kMapR + 2); y++)
        for (int x = (int)(kMapCx - kMapR - 2); x <= (int)(kMapCx + kMapR + 2); x++)
        {
            float dx = x - kMapCx, dy = y - kMapCy, d = sqrtf(dx * dx + dy * dy) / kMapR;
            if (d > 1.012f) continue;
            uint32_t v = RGBA((int)(10 + 10 * (1 - d)), (int)(22 + 22 * (1 - d)), (int)(18 + 12 * (1 - d)), 225);
            float gx = dx / s, gy = dy / s;
            if (fabsf(gx - 100 * roundf(gx / 100)) < 0.6f / s * 1.2f || fabsf(gy - 100 * roundf(gy / 100)) < 0.6f / s * 1.2f)
                v = RGBA(34, 58, 46, 225);
            if (d > 0.985f) v = RGBA(120, 170, 140, 235);
            Put(c, x, y, v);
        }
    /* the roads, faint */
    for (int i = 0; i < g_roadCount; i++)
    {
        float x, y;
        MapToPx(g_road[i][0], g_road[i][1], &x, &y);
        if ((x - kMapCx) * (x - kMapCx) + (y - kMapCy) * (y - kMapCy) < (kMapR - 3) * (kMapR - 3)) Disc(c, x, y, 1.3f, RGBA(150, 140, 110, 150));
    }
    /* north */
    if (g_front) Text(c, (int)kMapCx - 4, (int)(kMapCy - kMapR - 2) - 16, "N", 2, RGBA(170, 210, 190, 255));
    else Triangle(c, kMapCx, kMapCy - kMapR + 1, kMapCx - 8, kMapCy - kMapR + 15, kMapCx + 8, kMapCy - kMapR + 15, RGBA(255, 228, 0, 255));
    /* the places: minor first, the important ones on top */
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < g_ptCount; i++)
        {
            const MapPoint& p = g_pts[i];
            bool minor = p.kind == MK_MINOR || p.kind == MK_OTHER;
            if ((pass == 0) != minor) continue;
            float x, y;
            MapToPx(p.x, p.y, &x, &y);
            PlaceIcon(c, p.kind, x, y, g_visited[i] && minor ? 0.6f : 1.0f);
            /* a place you have been to: checked off */
            if (g_done[i])
            {
                Disc(c, x + 10, y - 10, 8, kOutline);
                Disc(c, x + 10, y - 10, 6.5f, RGBA(86, 232, 120, 255));
                Text(c, (int)x + 6, (int)y - 15, "v", 2, kInk);
            }
            else if (g_visited[i] && !minor && p.kind != MK_EXTRACTION && p.kind != MK_OBJECTIVE && p.kind != MK_OBJECTIVE_SITE)
            {
                Disc(c, x + 9, y - 9, 6.5f, kOutline);
                Disc(c, x + 9, y - 9, 5.2f, RGBA(86, 232, 120, 255));
                Text(c, (int)x + 6, (int)y - 13, "v", 1, kInk);
            }
        }
    g_mapDrawn = true;
    if (!g_front) return;
    /* the key, along the right edge */
    static const struct { int kind; const char* name; } kKey[] = {
        {MK_OBJECTIVE, "OBJECTIVE"}, {MK_EXTRACTION, "EXTRACT"}, {MK_OUTPOST, "ENEMY BASE"}, {MK_POI, "UNKNOWN"}};
    int ky = 66;
    const int kx = W - 156;
    for (const auto& k : kKey)
    {
        PlaceIcon(c, k.kind, (float)kx, (float)ky + 7, 0.72f);
        Text(c, kx + 16, ky, k.name, 2, RGBA(200, 220, 210, 255));
        ky += 30;
    }
    g_mapDrawn = true;
}

static void DrawMap(V3 me, float heading)
{
    if (!g_mapDrawn) DrawMapBase();
    Canvas& c = g_canvas;
    memcpy(g_px, g_mapPx, sizeof g_px);
    float px, py;
    MapToPx(me.x, me.y, &px, &py);
    /* the movers near me */
    float s = kMapR / (g_radius > 10 ? g_radius : 300);
    for (int i = 0; i < g_dotCount; i++) Disc(c, px + g_dots[i].x * s, py - g_dots[i].y * s, 2.6f, RGBA(255, 60, 40, 255));
    /* me: an arrow along my view */
    float fx = cosf(heading), fy = -sinf(heading), rx = -fy, ry = fx;
    Triangle(c, px + fx * 15, py + fy * 15, px - fx * 9 + rx * 9, py - fy * 9 + ry * 9, px - fx * 9 - rx * 9, py - fy * 9 - ry * 9, RGBA(0, 0, 0, 220));
    Triangle(c, px + fx * 12, py + fy * 12, px - fx * 7 + rx * 7, py - fy * 7 + ry * 7, px - fx * 7 - rx * 7, py - fy * 7 - ry * 7, RGBA(90, 255, 130, 255));
    if (g_front) { TopLine(c, 2); Vitals(c); return; }
    /* the plate's other end, under each other: the time left, kills and combo, the rounds; small, the frame rate */
    const int x = 416;
    const uint32_t label = RGBA(150, 168, 160, 255), white = RGBA(236, 240, 238, 255), yellow = RGBA(255, 228, 0, 255);
    char t[24];
    int y = 34;
    if (g_missionLeft >= 0)
    {
        int s = (int)g_missionLeft;
        snprintf(t, sizeof t, "%d:%02d", s / 60, s % 60);
        TextPx(c, x, y, "TIME LEFT", 15, label);
        TextPx(c, x, y + 24, t, 44, s < 300 ? RGBA(240, 120, 80, 255) : white);
        y += 92;
    }
    if (g_ammo[0]) { TextPx(c, x, y, "ROUNDS", 15, label); TextPx(c, x, y + 24, g_ammo, 28, RGBA(255, 232, 150, 255)); y += 76; }
    int kills, best;
    HudKillStats(&kills, &best);
    if (kills > 0)
    {
        float left;
        int now = HudCombo(&left);
        snprintf(t, sizeof t, "%d", kills);
        TextPx(c, x, y, "KILLS", 15, label);
        TextPx(c, x, y + 24, t, 28, white);
        if (now >= 2 || best >= 2)
        {
            snprintf(t, sizeof t, "X%d", now >= 2 ? now : best);
            TextPx(c, x + 110, y, now >= 2 ? "COMBO" : "BEST", 15, label);
            TextPx(c, x + 110, y + 24, t, 28, now >= 2 ? yellow : white);
        }
    }
    if (g_hpMax > 0 && g_hp >= 0 && g_cfg.hud == HUD_GAME)
    {
        float f = Clampf((float)g_hp / (float)g_hpMax, 0, 1);
        Fill(c, x, H - 74, W - 26, H - 62, RGBA(40, 48, 50, 255));
        Fill(c, x, H - 74, x + (int)((W - 26 - x) * f), H - 62, f > 0.6f ? RGBA(110, 220, 120, 255) : f > 0.3f ? RGBA(240, 200, 60, 255) : RGBA(240, 80, 60, 255));
    }
    if (g_status[0]) TextPx(c, x, H - 46, g_status, 14, label);
}

static bool g_lastMap;
void MapLog()
{
    if (!ReadMap()) { LOG("lab: map: no level data (not in a mission?)"); return; }
    V3 me = {0, 0, 0};
    M3 r;
    bool have = g_avatar.unit && BodyNodeWorld(0, &me, &r);
    LOG("lab: map: %d places, radius %.0f m; I am %s at %.1f %.1f", g_ptCount, (double)g_radius, have ? "" : "(not known)", (double)me.x, (double)me.y);
    for (int i = 0; i < g_ptCount; i++)
        LOG("lab: map place %d: kind %d at %.1f %.1f (%.0f m from me)", i, g_pts[i].kind, (double)g_pts[i].x, (double)g_pts[i].y,
            (double)sqrtf((g_pts[i].x - me.x) * (g_pts[i].x - me.x) + (g_pts[i].y - me.y) * (g_pts[i].y - me.y)));
    g_mapDrawn = false;
    ScanMovers(me, 150);
    DrawMap(me, 90 * kDeg);
    wchar_t path[MAX_PATH];
    swprintf(path, MAX_PATH, L"%ls\\pad.bmp", LabDir());
    SaveBmp(path, g_px, W, H);
    LOG("lab: map: the pad's image in pad.bmp (%d movers within 150 m)", g_dotCount);
}

void MapSign(float sx, float sy) { g_sign[0] = sx < 0 ? -1.0f : 1.0f; g_sign[1] = sy < 0 ? -1.0f : 1.0f; g_block = 0; LOG("lab: map: generator to world sign %.0f %.0f", (double)g_sign[0], (double)g_sign[1]); }

void PanelTick(const PanelInput& in)
{
    double now = NowSeconds();
    XrSetPanelVisible(g_cfg.panel && in.visible);
    if (!g_cfg.panel || !in.visible) return;
    if (in.front != g_front) { Layout(in.front); g_mapDrawn = false; g_nextDraw = 0; }
    bool map = in.map && (now < g_nextRead ? g_ptCount > 0 : ReadMap());
    if (now >= g_nextRead) g_nextRead = now + 5;
    if (map != g_lastMap) { g_lastMap = map; g_nextRadar = 0; }
    /* on the ship nothing moves worth a radar: the pad keeps its frame rate line alone (the user: "minimap is still
     * present on the ship when it is not necessary") */
    if (!map && !in.radar)
    {
        if (now >= g_nextDraw)
        {
            Clear(g_canvas, RGBA(0, 0, 0, 0));
            TopLine(g_canvas, 3);
            XrSetPanelImage(g_px, W, H);
            g_nextDraw = now + 1.0 / 15;
        }
        return;
    }
    if (now >= g_nextRadar) { ScanMovers(in.me, map ? 150 : g_cfg.radarRange); g_nextRadar = now + 0.25; }
    /* The game's objectives (ObjectiveManager: +0x24 count, +0x50 descriptors, +0x60 instances of 0x1078 bytes with their state at
     * +0x1018: 1 while active, 0 not yet). One that leaves 1 is taken as done, and the map's objective nearest it checked off;
     * each change goes to the log (what the other values mean is still to be seen in a whole mission). */
    if (map && now >= g_nextObjectives)
    {
        g_nextObjectives = now + 1;
        uintptr_t om = (uintptr_t)hf_global_ObjectiveManager(g_mod), list = 0, inst = 0;
        uint32_t n = 0;
        static uint32_t was[32];
        static uintptr_t wasFor;
        if (om && !g_hf->read(om + 0x24, &n, 4) && n <= 32 && !g_hf->read(om + 0x50, &list, 8) && !g_hf->read(om + 0x60, &inst, 8) && list && inst)
        {
            if (wasFor != g_block) { memset(was, 0xFF, sizeof was); wasFor = g_block; }
            for (uint32_t i = 0; i < n; i++)
            {
                uint32_t st = 0, e = 0;
                uintptr_t d = 0;
                if (g_hf->read(inst + i * 0x1078ull + 0x1018, &st, 4) || st == was[i]) continue;
                V3 at = {0, 0, 0};
                bool placed = false;
                if (!g_hf->read(list + i * 8ull, &d, 8) && d && !g_hf->read(d + 8, &e, 4))
                    if (uint32_t u = WeaponsUnitOf(e))
                        if (const float* m = g_eng.worldPose(u, 0)) { float w[16]; if (!g_hf->read((uintptr_t)m, w, sizeof w)) { at = {w[12], w[13], w[14]}; placed = true; } }
                LOG("map: objective %u at %.0f %.0f: state %u -> %u", i, (double)at.x, (double)at.y, was[i] == 0xFFFFFFFFu ? 999u : was[i], st);
                if (was[i] == 1 && st != 1 && placed)
                {
                    int best = -1;
                    float bestD = 45 * 45;
                    for (int k = 0; k < g_ptCount; k++)
                    {
                        if (g_pts[k].kind != MK_OBJECTIVE && g_pts[k].kind != MK_OBJECTIVE_SITE) continue;
                        float dx = g_pts[k].x - at.x, dy = g_pts[k].y - at.y;
                        if (dx * dx + dy * dy < bestD) { bestD = dx * dx + dy * dy; best = k; }
                    }
                    if (best >= 0) { g_done[best] = true; g_mapDrawn = false; }
                }
                was[i] = st;
            }
        }
    }
    /* the places you come within 25 m of are checked off */
    if (map)
        for (int i = 0; i < g_ptCount; i++)
        {
            float dx = g_pts[i].x - in.me.x, dy = g_pts[i].y - in.me.y;
            if (!g_visited[i] && dx * dx + dy * dy < 625) { g_visited[i] = true; g_mapDrawn = false; }
        }
    if (now >= g_nextDraw)
    {
        if (map) DrawMap(in.me, in.heading);
        else DrawRadar(in.heading);
        XrSetPanelImage(g_px, W, H);
        g_nextDraw = now + 1.0 / 15;
    }
}
