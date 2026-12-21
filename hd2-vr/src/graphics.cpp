/* The graphics level (graphics= in hd2vr.ini; F3 the next one): the size of each eye's picture, the size the game draws
 * its world at before DLSS makes the picture from it - that one is the cost - and the display settings VR needs.
 *
 * The game's own options cannot ask for an eye's shape, and a new HellForge profile starts borderless, at the monitor's
 * size, without DLSS (no right eye then: eyes.cpp). So the mod sets them through the engine, as its options do
 * (stingray.Application.set_user_setting, apply_user_settings: lua.cpp): a window the size of the picture, the inner
 * size, NVIDIA DLSS (FSR on other cards, 0.44), no motion blur, no depth of field, no dynamic resolution, no frame limit of the game's, and the clouds
 * at their highest quality and without async compute (where each eye can have its own: eyes.cpp). Applying them makes the
 * game's textures again (half a second): both eyes rest meanwhile. A new inner size goes only with a new window size - the engine makes its textures
 * again for that, and the lab's game crashed with the one and not the other: when the window is right already, it is asked
 * for 8 pixels wider, and the mod's own window keeping takes those off. The profile's settings file is copied once, before
 * the first change (user_settings.config.before-hd2vr). graphics=custom leaves all of it alone.
 *
 * They are saved too. At login the game puts its settings back to what its file held as it started, without applying them:
 * with the old sizes there any later change in its options brought those back - a window smaller than the world it draws,
 * which DLSS refuses (grey static, no 3D, until F3: 0.25). So on the ship they are written down once more (g_quiet).
 *
 * graphics=auto starts with the level for the graphics card, and says on the ship that F3 changes it (a tester played the
 * 0.25 beta, which started on high for everyone, "very laggy" before they found F3).
 *
 * With 3D on (trim_views, 0.39) each eye's picture reaches as far as that eye sees to each side, not as far as the furthest side all
 * round (a Quest 3 sees 54 degrees outwards and 40 inwards, 44 up and 55 down): as sharp, a quarter to a third fewer pixels. So a
 * level has two sizes, and 3D switched on or off is another size to set, as another level is.
 *
 * HDR and motion blur are switched off whatever the level, custom too: an HDR picture is one no headset's software takes (a tester,
 * 0.37: "no picture format both the game and the headset know"), and a blur made for a monitor smears a turning head.
 *
 * F3's choice is kept in that settings file too (hd2vr_level = "high>low": hd2vr.ini's level then, and the one chosen; a
 * line changed in hd2vr.ini since wins), and the other choices the same way (hd2vr_options: options.cpp). A mod's own folder cannot keep them:
 * HellForge runs a zip from a copy, and a sandboxed game (its default) may not write there. */
#include "common.h"

/* detail: the game picks an object's model by how big it is on the screen, and in a view as wide as a headset's everything
 * is small: things a few steps away already had their far models. Its own best is 1.5 (object detail at its highest). */
static const struct Level { const char* name; int w, h, innerW, innerH; float detail; } kLevels[] = {
    {"low", 1536, 1616, 1024, 1072, 1.5f}, {"medium", 1832, 1920, 1216, 1280, 2.0f}, {"high", 2176, 2288, 1456, 1528, 2.5f}, {"ultra", 2560, 2688, 1712, 1792, 3.5f}};
enum { LEVELS = sizeof kLevels / sizeof *kLevels };

static int g_applied = -1;           /* the level in force (-1: none of ours yet) */
static struct Sizes { int w, h, iw, ih; bool trim; } g_sizes, g_asked; /* ... at these sizes (trim: of what each eye sees); asked for */
/* a level's sizes: the picture's, the one the world is drawn at. trim: as much of it as each eye sees (in steps the engine and DLSS
 * take) */
static bool LevelSize(int level, bool trim, int* w, int* h, int* iw, int* ih)
{
    if (level < 0 || level >= LEVELS) return false;
    const Level& l = kLevels[level];
    *w = l.w; *h = l.h; *iw = l.innerW; *ih = l.innerH;
    float across, down;
    if (!trim || !GameTrim((float)l.w / (float)l.h, &across, &down)) return true;
    auto step = [](int v, float share, int by) { return ((int)ceilf((float)v * share / (float)by)) * by; };
    if (across < 0.97f) { *w = step(l.w, across, 8); *iw = step(l.innerW, across, 8); }
    if (down < 0.97f) { *h = step(l.h, down, 16); *ih = step(l.innerH, down, 8); }
    return true;
}
/* 3D on: the trimmed size */
static bool WantTrim()
{
    float a, d;
    return g_cfg.trimViews && (g_cfg.stereo == 1 || g_cfg.stereo == 3) && GraphicsTwoEyes() && GameTrim(1832.0f / 1920.0f, &a, &d);
}
static Sizes Wanted()
{
    Sizes s = {};
    s.trim = WantTrim();
    LevelSize(g_cfg.graphics, s.trim, &s.w, &s.h, &s.iw, &s.ih);
    return s;
}
/* (a headset's view given a little differently is no other size) */
static bool Near(const Sizes& a, const Sizes& b) { return a.trim == b.trim && abs(a.w - b.w) * 25 <= b.w && abs(a.h - b.h) * 25 <= b.h; }
static double g_askAt = -1, g_busyUntil = -1, g_retryAt;
static volatile LONG g_answer;       /* 0 none, 1 changed, 2 the same already, -1 failed */
static bool g_check = true;
static int g_iniLevel;               /* hd2vr.ini's */
static volatile LONG g_chosen = -2;  /* F3's of the last time: -2 not asked yet, -1 asked, else the level + 1 (0 none) */
static char g_kept[200];             /* what options.cpp kept */
static bool g_keepOptions;           /* something of options.cpp's was chosen: to be kept */
static bool g_tellLevel;             /* the level was chosen by the card: said on the ship, until F3 is pressed once */
static bool g_keep;                  /* F3 pressed: to be kept */
/* set them again though they read the same, the window's size with them. At first too: a game that starts with its window at the
 * right size has not made what DLSS draws into, whatever its settings say - no 3D on the ship until it was repaired there, and
 * any other setting applied before that closed the game as it left the title */
static bool g_force = true;
static bool g_quiet;                 /* only written down: the level is in force already */
static char g_labFx[600];            /* lab: more set() lines for the next level's settings */
void GraphicsLabFx(const char* lua)
{
    snprintf(g_labFx, sizeof g_labFx, "%s\n", lua);
    g_force = g_check = true;
    LOG("graphics: lab: with the next settings: %s", lua);
}

int GraphicsLevel(const char* name)
{
    for (int i = 0; i < LEVELS; i++) if (!_stricmp(name, kLevels[i].name)) return i;
    return _stricmp(name, "auto") ? GRAPHICS_CUSTOM : GRAPHICS_AUTO;
}
const char* GraphicsName(int level) { return level >= 0 && level < LEVELS ? kLevels[level].name : level == GRAPHICS_AUTO ? "auto" : "custom"; }
/* each eye's picture = the window's size; 0 until the level is the game's: the engine sets the window itself, with the inner
 * size (below) - not the mod first */
bool GraphicsWindow(int* w, int* h)
{
    if (g_cfg.graphics == GRAPHICS_CUSTOM) return false;
    *w = *h = 0;
    if (g_cfg.graphics < 0 || g_applied < 0 || g_applied != g_cfg.graphics || g_askAt >= 0) return true;
    *w = g_sizes.w;
    *h = g_sizes.h;
    return true;
}
bool GraphicsInner(int* w, int* h)
{
    if (g_applied < 0) return false;
    *w = g_sizes.iw;
    *h = g_sizes.ih;
    return true;
}
bool GraphicsBusy() { return NowSeconds() < g_busyUntil; }
/* From VR's start until the level is the game's, and its textures are made: the title does not go on to the ship meanwhile (with a
 * headset connected late that was the first thing VR did). */
static double g_setAt = -10;
bool GraphicsSettling(double now)
{
    static double since = -1;
    if (since < 0) since = now;
    bool wanted = g_chosen < 0 || g_cfg.graphics == GRAPHICS_AUTO || (g_cfg.graphics >= 0 && g_applied != g_cfg.graphics);
    return now - g_setAt < 3 || (wanted && now - since < 12);
}
void GraphicsCheck() { g_check = true; }
void GraphicsKeep() { g_keepOptions = true; }
void GraphicsRepair()
{
    static int times;
    if (g_cfg.graphics < 0 || g_applied < 0 || g_askAt >= 0 || !GraphicsTwoEyes() || times >= 8) return;
    times++;
    LOG("graphics: the game's %s does not run: its display settings set again", GraphicsFsr() ? "FSR" : "DLSS");
    g_check = g_force = true;
}

bool GraphicsSize(int level, int* w, int* h)
{
    if (level < 0 || level >= LEVELS) return false;
    int iw, ih;
    return LevelSize(level, WantTrim(), w, h, &iw, &ih);
}
void GraphicsSet(int level)
{
    if (g_chosen < 0 || level < 0 || level >= LEVELS || level == g_cfg.graphics) return;
    g_cfg.graphics = level;
    g_keep = true;
    g_tellLevel = false;
    int w, h, iw, ih;
    LevelSize(level, WantTrim(), &w, &h, &iw, &ih);
    LOG("graphics: %s: %dx%d an eye, its world drawn at %dx%d", kLevels[level].name, w, h, iw, ih);
    g_check = true;
    g_retryAt = 0;
}

/* HellForge's profiles folder (userdata\profiles; the game's LOCALAPPDATA is userdata\environment\Local) */
static bool ProfilesDir(wchar_t* profiles, size_t n)
{
    wchar_t local[MAX_PATH] = L"";
    if (!GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH)) return false;
    swprintf(profiles, n, L"%ls\\..\\..\\userdata\\profiles", local); /* a sandboxed game's own copy */
    if (GetFileAttributesW(profiles) == INVALID_FILE_ATTRIBUTES) swprintf(profiles, n, L"%ls\\..\\..\\profiles", local);
    return true;
}

/* each HellForge profile's settings as they were, once */
static void KeepOldSettings()
{
    static bool done;
    if (done) return;
    done = true;
    wchar_t profiles[MAX_PATH + 40], find[MAX_PATH + 48];
    if (!ProfilesDir(profiles, MAX_PATH + 40)) return;
    swprintf(find, MAX_PATH + 48, L"%ls\\*", profiles);
    WIN32_FIND_DATAW f;
    HANDLE h = FindFirstFileW(find, &f);
    if (h == INVALID_HANDLE_VALUE) return;
    do
    {
        if (!(f.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || f.cFileName[0] == L'.') continue;
        wchar_t from[MAX_PATH * 2], to[MAX_PATH * 2];
        swprintf(from, MAX_PATH * 2, L"%ls\\%ls\\user_settings.config", profiles, f.cFileName);
        swprintf(to, MAX_PATH * 2, L"%ls.before-hd2vr", from);
        if (CopyFileW(from, to, TRUE)) LOG("graphics: the game's display settings kept as they were: %ls", to);
    } while (FindNextFileW(h, &f));
    FindClose(h);
}

/* camera_shake_strength = 0 in one game settings file (lines "key = value"); true if it changed */
static bool NoShakeIn(const wchar_t* path)
{
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return false;
    static char text[1 << 16];
    DWORD got = 0;
    BOOL read = ReadFile(f, text, sizeof text - 1, &got, NULL);
    CloseHandle(f);
    if (!read || got >= sizeof text - 1) return false;
    text[got] = 0;
    const char* key = "camera_shake_strength";
    char* at = strstr(text, key);
    if (!at || (at > text && at[-1] != '\n')) return false;
    char* value = at + strlen(key);
    while (*value == ' ' || *value == '=') value++;
    if (atof(value) == 0.0) return false;
    char* end = value;
    while (*end && *end != '\r' && *end != '\n') end++;
    f = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD put;
    bool ok = WriteFile(f, text, (DWORD)(value - text), &put, NULL) && WriteFile(f, "0", 1, &put, NULL) &&
              WriteFile(f, end, (DWORD)(got - (end - text)), &put, NULL);
    CloseHandle(f);
    return ok;
}

/* The game's camera shakes (an explosion's, the sprint's) move only the camera they play on - with both eyes drawn by
 * the game, the left eye's: a tester saw them in that eye only. Like motion blur, they go: camera_shake_strength = 0 in
 * every profile's game settings (saves\<id>_user_settings.config), before the game reads them at login. */
void GraphicsNoShake()
{
    wchar_t profiles[MAX_PATH + 40], find[MAX_PATH * 2], saves[MAX_PATH * 2];
    if (!ProfilesDir(profiles, MAX_PATH + 40)) return;
    swprintf(find, MAX_PATH * 2, L"%ls\\*", profiles);
    WIN32_FIND_DATAW f, g;
    HANDLE h = FindFirstFileW(find, &f);
    if (h == INVALID_HANDLE_VALUE) return;
    int n = 0;
    do
    {
        if (!(f.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || f.cFileName[0] == L'.') continue;
        swprintf(find, MAX_PATH * 2, L"%ls\\%ls\\saves\\*_user_settings.config", profiles, f.cFileName);
        HANDLE k = FindFirstFileW(find, &g);
        if (k == INVALID_HANDLE_VALUE) continue;
        do
        {
            swprintf(saves, MAX_PATH * 2, L"%ls\\%ls\\saves\\%ls", profiles, f.cFileName, g.cFileName);
            if (NoShakeIn(saves)) n++;
        } while (FindNextFileW(k, &g));
        FindClose(k);
    } while (FindNextFileW(h, &f));
    FindClose(h);
    if (n) LOG("graphics: the game's camera shake off in %d settings file(s) (both eyes only match without it)", n);
}

/* The level for a card (graphics=auto): the one it should keep 45 a second at with both eyes, as far as the few measured
 * (an RTX 4070 laptop: 35 a second at low; a tester's 3090: 45 between low and medium) and the cards' usual order say. */
static wchar_t g_card[128];
static int LevelFor(const wchar_t* card)
{
    const wchar_t* rtx = wcsstr(card, L"RTX");
    int n = 0;
    while (rtx && *rtx && (*rtx < L'0' || *rtx > L'9')) rtx++;
    if (rtx) n = (int)wcstol(rtx, NULL, 10);
    bool ti = wcsstr(card, L" Ti") != NULL, super = wcsstr(card, L"SUPER") != NULL, laptop = wcsstr(card, L"Laptop") != NULL;
    if (!rtx)
    {
        /* (0.44: AMD, with FSR - a tester's RX 6800 XT held medium with one picture for both eyes) */
        const wchar_t* rx = wcsstr(card, L"RX ");
        int m = rx ? (int)wcstol(rx + 3, NULL, 10) : 0;
        return m == 7900 || (m == 9070 && wcsstr(card, L"XT")) ? 1 : 0;
    }
    if (laptop) return n == 4090 || n == 5090 || n == 5080 ? 1 : 0;
    if (n == 4080 || n == 4090 || n == 5080 || n == 5090 || (n == 5070 && ti)) return 2;
    if ((n == 4070 && (ti || super)) || n == 5070 || (n == 3090 && ti)) return 1;
    return 0;
}

/* an NVIDIA RTX card: DLSS */
bool GraphicsRtx()
{
    static int known = -1;
    ID3D12Device* dev = XrDevice();
    if (known >= 0 || !dev) return known == 1;
    known = 0;
    IDXGIFactory4* factory = NULL;
    IDXGIAdapter1* a = NULL;
    typedef HRESULT(WINAPI * FactoryFn)(REFIID, void**);
    HMODULE dxgi = GetModuleHandleW(L"dxgi.dll");
    FactoryFn make = dxgi ? (FactoryFn)(void*)GetProcAddress(dxgi, "CreateDXGIFactory1") : NULL;
    if (make && SUCCEEDED(make(__uuidof(IDXGIFactory4), (void**)&factory)))
    {
        if (SUCCEEDED(factory->EnumAdapterByLuid(dev->GetAdapterLuid(), __uuidof(IDXGIAdapter1), (void**)&a)))
        {
            DXGI_ADAPTER_DESC1 d;
            if (SUCCEEDED(a->GetDesc1(&d)))
            {
                known = d.VendorId == 0x10DE && wcsstr(d.Description, L"RTX") != NULL;
                wcscpy(g_card, d.Description);
                LOG("graphics: %ls: %s", d.Description, known ? "DLSS" : "no DLSS: the game's FSR, for both eyes too (upscaler=auto)");
            }
            a->Release();
        }
        factory->Release();
    }
    return known == 1;
}

/* (0.44) FSR, the game's other upscaler, in DLSS's place: on any card without DLSS (upscaler=auto), or as chosen (upscaler=fsr).
 * Both eyes come with it too (stereo.cpp's FSR part). The game's setting `upscaling_method` (the lab, 0.44): 2 FSR, 3 DLSS, 4 not
 * FSR (XeSS, it seems); 0 and 1 no upscaler - the game falls back to 1 where the one chosen is not there. */
bool GraphicsFsr()
{
    if (!XrDevice()) return false;
    bool rtx = GraphicsRtx();
    return g_cfg.upscaler == 2 || (g_cfg.upscaler == 0 && !rtx);
}
bool GraphicsTwoEyes() { return GraphicsFsr() || GraphicsRtx(); }

static void Chosen(bool ok, const char* result)
{
    const char* ini = GraphicsName(g_iniLevel);
    size_t n = strlen(ini);
    char name[16] = "";
    if (ok && !strncmp(result, ini, n) && result[n] == '>') sscanf(result + n + 1, "%15[a-z]", name);
    int level = GraphicsLevel(name);
    if (level >= 0) LOG("graphics: %s, as chosen with F3 (hd2vr.ini: %s)", kLevels[level].name, ini);
    const char* kept = ok ? strchr(result, '|') : NULL;
    if (kept) snprintf(g_kept, sizeof g_kept, "%s", kept + 1);
    InterlockedExchange(&g_chosen, level + 1);
}

static void Answer(bool ok, const char* result)
{
    LOG("graphics: the game's display settings: %s", ok ? result : "NOT changed");
    if (!ok) LOG("graphics: %s", result);
    InterlockedExchange(&g_answer, !ok ? -1 : !strncmp(result, "set", 3) ? 1 : 2);
}

static void Plain(bool ok, const char* result) { LOG("graphics: the game's display settings: %s%s", ok ? "" : "NOT changed: ", result); }

/* the game thread, each frame: the level wanted made the game's - at the title, on the ship, in a mission; never as the
 * game's worlds swap */
void GraphicsFrame(double now, bool calm)
{
    if (g_chosen < 0)
    {
        g_iniLevel = g_cfg.graphics;
        if (g_chosen == -2 && XrDevice() && LuaRun("local u = stingray.Application.user_setting return tostring(u('hd2vr_level'))..'|'..tostring(u('hd2vr_options'))", Chosen))
            InterlockedCompareExchange(&g_chosen, -1, -2);
        if (g_chosen < 0) return;
    }
    static bool first = true;
    if (first)
    {
        first = false;
        if (g_chosen) g_cfg.graphics = g_chosen - 1;
        else if (g_cfg.graphics == GRAPHICS_AUTO)
        {
            g_cfg.graphics = GraphicsTwoEyes() ? LevelFor(g_card) : 1; /* (one picture for both eyes: half the work) */
            g_tellLevel = true;
            LOG("graphics: %s, for this card (F3: the next)", GraphicsName(g_cfg.graphics));
        }
        OptionsLoad(g_kept);
    }
    static double tellAt = -1;
    if (g_tellLevel && GameState() == HF_STATE_SHIP)
    {
        if (tellAt < 0) tellAt = now + 6;
        if (now > tellAt)
        {
            char title[40];
            snprintf(title, sizeof title, "graphics: %s", GraphicsName(g_cfg.graphics));
            Notice(title, "for this card - game menu: VR settings");
            g_tellLevel = false;
        }
    }
    if (g_keepOptions && g_askAt < 0)
    {
        char kept[sizeof g_kept], code[sizeof kept + 120];
        OptionsKept(kept, sizeof kept);
        snprintf(code, sizeof code, "local A = stingray.Application A.set_user_setting('hd2vr_options', '%s') A.save_user_settings()", kept);
        if (LuaRun(code, NULL)) g_keepOptions = false;
    }
    LONG answer = InterlockedExchange(&g_answer, 0);
    if (answer)
    {
        g_askAt = -1;
        g_busyUntil = now + (answer == 1 ? 1.5 : 0);
        if (answer == 1) g_setAt = now;
        if (answer > 0) { g_applied = g_cfg.graphics; g_sizes = g_asked; }
        else g_retryAt = now + 10;
    }
    static bool ship;
    if (!ship && GameState() == HF_STATE_SHIP) { ship = true; if (g_applied >= 0) g_check = g_quiet = true; }
    /* the game's own settings (custom): only what VR cannot show is switched off - at the start, and after its options were open. Written
     * for the next start, not applied: applied while it ran, the game fell over a few seconds on, twice (the 0.39 lab, an access
     * violation at helldivers2.exe+0x23ff80 on a worker thread). Until then an HDR picture is turned into a plain one (xr.cpp). */
    if (g_cfg.graphics == GRAPHICS_CUSTOM && g_check && calm && g_askAt < 0 && now >= g_retryAt && XrDevice())
    {
        KeepOldSettings();
        if (LuaRun("local A, c = stingray.Application, false\n"
                   "local function set(v, ...) if A.user_setting(...) == v then return end c = true local k = {...}; k[#k + 1] = v; A.set_user_setting(unpack(k)) end\n"
                   "local R = 'render_settings'\n"
                   "set(false, 'prefer_hdr') set(false, R, 'hdr_enabled') set(false, R, 'motion_blur_enabled') set(0, R, 'motion_blur_amount_multiplier') set(false, R, 'vrs_enabled')\n"
                   "if c then A.save_user_settings() end return c and 'HDR and motion blur off from the next start, the rest as it is (custom)' or 'left as they are (custom)'", Plain)) g_check = false;
        else g_retryAt = now + 2;
        return;
    }
    if (g_cfg.graphics < 0 || !calm || g_askAt >= 0 || now < g_retryAt || !XrDevice()) return;
    /* (3D on, and the headset has not said yet how far each eye sees: the sizes wait for it, a few seconds at most) */
    {
        static double since = -1;
        float a, d;
        if (since < 0) since = now;
        if (g_applied < 0 && g_cfg.trimViews && g_cfg.stereo && GraphicsTwoEyes() && !GameTrim(1, &a, &d) && now - since < 6) return;
    }
    Sizes want = Wanted();
    bool resize = g_applied == g_cfg.graphics && !Near(want, g_sizes);
    if (!g_check && g_applied == g_cfg.graphics && !resize) return;
    /* both eyes rest from now: the settings change a third of a second on */
    static double restAt = -1;
    if (g_applied != g_cfg.graphics || g_force || resize) g_quiet = false;
    if (g_quiet) restAt = 0;
    if (restAt < 0) { restAt = now; g_busyUntil = now + 5; return; }
    if (now - restAt < 0.35) return;
    restAt = -1;
    KeepOldSettings();
    const Level& l = kLevels[g_cfg.graphics];
    g_asked = want;
    if (resize) LOG("graphics: %s for 3D %s: %dx%d an eye, its world drawn at %dx%d", l.name, want.trim ? "on, as far as each eye sees" : "off", want.w, want.h, want.iw, want.ih);
    RECT window = {0, 0, 0, 0};
    GetClientRect(XrGameWindow(), &window);
    char keep[120] = "";
    if (g_keep) snprintf(keep, sizeof keep, "A.set_user_setting('hd2vr_level', '%s>%s')\n", GraphicsName(g_iniLevel), l.name);
    char code[3800];
    snprintf(code, sizeof code,
        "local A, changed = stingray.Application, false\n"
        "%s"
        "local function set(v, ...)\n"
        "  local old, same = A.user_setting(...)\n"
        "  if type(v) == 'table' then same = type(old) == 'table' and old[1] == v[1] and old[2] == v[2] else same = old == v or type(v) == 'number' and type(old) == 'number' and math.abs(old - v) < 0.01 end\n"
        "  if same then return end\n"
        "  changed = true\n"
        "  local k = {...}; k[#k + 1] = v; A.set_user_setting(unpack(k))\n"
        "end\n"
        "local R = 'render_settings'\n"
        "set(false, 'fullscreen') set(false, 'borderless_fullscreen') set(false, 'maximized_window') set(false, 'vsync')\n"
        "set(false, 'framerate_limit_enabled') set(0, 'drs_target_setting')\n"
        "set(false, 'prefer_hdr') set(false, R, 'hdr_enabled')\n"
        "local w, h, iw, ih, now, force, quiet = %d, %d, %d, %d, %d, %s, %s\n"
        "local s, i = A.user_setting('screen_resolution'), A.user_setting(R, 'render_resolution')\n"
        "if type(s) ~= 'table' then s = {0, 0} end\n"
        "if force or type(i) ~= 'table' or i[1] ~= iw or i[2] ~= ih then\n"
        "  changed = true\n"
        "  local to = now == w and not quiet and w + 8 or w\n"
        "  set({force and s[1] == to and to + 8 or to, h}, 'screen_resolution') set({iw, ih}, R, 'render_resolution')\n"
        "elseif s[2] ~= h or (s[1] < w or s[1] > w + 16) then set({w, h}, 'screen_resolution') end\n"
        "set(false, R, 'motion_blur_enabled') set(0, R, 'motion_blur_amount_multiplier') set(false, R, 'dof_enabled') set(%d / 100, R, 'lod_selection_multiplier')\n"
        /* (0.35: smoke, fire and explosions far off looked blocky to testers - "the nuke cloud, or lava explosions in the
         * distant look blocky". Variable rate shading shades the low-detail parts of the picture in 2x2 and 4x4 blocks, and
         * the particle qualities under High draw effects at a lower resolution: across a headset's wide view, after DLSS,
         * those blocks show. VRS off, the particles at High at least.) */
        "set(false, R, 'vrs_enabled')\n"
        "local pq = A.user_setting(R, 'particle_quality') if type(pq) == 'number' and pq < 2 then set(2, R, 'particle_quality') end\n"
        "local fx = ' (effects: particle quality '..tostring(A.user_setting(R, 'particle_quality'))..' of 3, variable rate shading off, volumetric fog '..tostring(A.user_setting(R, 'volumetric_fog_quality'))..' of 3)'\n"
        "%s%s"
        "if changed and not quiet then A.apply_user_settings() end\n"
        "if changed or %s then A.save_user_settings() end\n"
        "return (not changed and 'the same' or quiet and 'written down again' or 'set')..fx",
        keep, want.w, want.h, want.iw, want.ih, (int)window.right, g_force ? "true" : "false", g_quiet ? "true" : "false", (int)(l.detail * 100 + 0.5f),
        GraphicsFsr() ? "set(2, R, 'upscaling_method') set(false, R, 'fsr_enabled') set(false, R, 'fxaa_enabled') set(true, R, 'taa_enabled') set(3, R, 'volumetric_clouds_quality') set(false, R, 'allow_async_compute')\n" :
        GraphicsRtx() ? "set(3, R, 'upscaling_method') set(false, R, 'fsr_enabled') set(false, R, 'fxaa_enabled') set(true, R, 'taa_enabled') set(3, R, 'volumetric_clouds_quality') set(false, R, 'allow_async_compute')\n" : "",
        g_labFx,
        g_keep ? "true" : "false");
    if (!LuaRun(code, Answer)) { g_retryAt = now + 2; g_busyUntil = now; return; }
    g_askAt = now;
    g_check = g_keep = g_force = g_quiet = false;
    g_labFx[0] = 0;
}
