/* The player's own key bindings, as the game has them.
 *
 * The mod plays by pressing keys. Up to 0.29 they were one player's (the stratagem arrows on the arrow keys, Space to dive, Q for
 * the support weapon), and on everyone else's PC a stratagem's code never reached the game, "ping" was a blow, a dive and the
 * support weapon did nothing. So: the game's defaults (its own list, content.thehelldiversgame.com/help/inputs.md), and over them
 * the file the game itself reads - input_settings.config in its cloud storage, whose folder HellForge gives the game in an
 * environment variable. An action in that file replaces all of its default bindings. Read at the start and again as the game's
 * menu closes (the controls may have been changed in it). hd2vr.ini's [keys] can still name a key for an action. */
#include "common.h"

struct Action { Key Settings::* key; const char* ini; const char* group; const char* name; const char* input; uint8_t how; WORD pad; uint8_t padHow; };
static const Action kActions[] = {
    {&Settings::keyForward, "forward", "Avatar", "MoveForward", "w", HOW_HOLD, 0, 0},
    {&Settings::keyBack, "back", "Avatar", "MoveBack", "s", HOW_HOLD, 0, 0},
    {&Settings::keyLeft, "left", "Avatar", "MoveLeft", "a", HOW_HOLD, 0, 0},
    {&Settings::keyRight, "right", "Avatar", "MoveRight", "d", HOW_HOLD, 0, 0},
    {&Settings::keySprint, "sprint", "Avatar", "Sprint", "left shift", HOW_HOLD, PAD_LS, HOW_PRESS},
    {&Settings::keyDive, "dive", "Avatar", "Dodge", "left alt", HOW_PRESS, PAD_B, HOW_DOUBLE},
    {&Settings::keyClimb, "climb", "Avatar", "Climb", "space", HOW_HOLD, PAD_A, HOW_LONG},
    {&Settings::keyCrouch, "crouch", "Avatar", "Crouch", "c", HOW_PRESS, PAD_B, HOW_TAP},
    {&Settings::keyReload, "reload", "Avatar", "Reload", "r", HOW_TAP, PAD_X, HOW_TAP},
    {&Settings::keyInteract, "interact", "Avatar", "Use", "e", HOW_HOLD, PAD_A, HOW_PRESS},
    {&Settings::keyStim, "stim", "Avatar", "QuickStim", "v", HOW_PRESS, PAD_DUP, HOW_PRESS},
    {&Settings::keyMelee, "melee", "Avatar", "Melee", "f", HOW_PRESS, PAD_RS, HOW_PRESS},
    {&Settings::keyFire, "fire", "Avatar", "Fire", "MouseButtonLeft", HOW_HOLD, 0, 0},
    {&Settings::keyAim, "aim", "Avatar", "Aim", "MouseButtonRight", HOW_HOLD, 0, 0},
    {&Settings::keyGrenade, "grenade", "Avatar", "ChangeEquipmentQuickGrenade", "g", HOW_HOLD, 0, 0},
    {&Settings::keyPrimary, "primary", "Avatar", "ChangeEquipmentPrimary", "1", HOW_PRESS, 0, 0},
    {&Settings::keySecondary, "secondary", "Avatar", "ChangeEquipmentSecondary", "2", HOW_PRESS, 0, 0},
    {&Settings::keySupport, "support", "Avatar", "ChangeEquipmentSupport", "3", HOW_PRESS, 0, 0},
    {&Settings::keyPing, "ping", "Player", "CommunicationSpot", "q", HOW_TAP, PAD_RB, HOW_TAP},
    {&Settings::keyStratagem, "stratagem_menu", "Stratagem", "Start", "left ctrl", HOW_HOLD, PAD_LB, HOW_HOLD},
    {&Settings::keyUp, "stratagem_up", "Stratagem", "Up", "w", HOW_PRESS, PAD_DUP, HOW_PRESS},
    {&Settings::keyDown, "stratagem_down", "Stratagem", "Down", "s", HOW_PRESS, PAD_DDOWN, HOW_PRESS},
    {&Settings::keyArrowLeft, "stratagem_left", "Stratagem", "Left", "a", HOW_PRESS, PAD_DLEFT, HOW_PRESS},
    {&Settings::keyArrowRight, "stratagem_right", "Stratagem", "Right", "d", HOW_PRESS, PAD_DRIGHT, HOW_PRESS},
    {&Settings::keyMenu, "menu", "Menu", "KeyboardToggleMenu", "escape", HOW_PRESS, PAD_START, HOW_PRESS},
};
enum { ACTIONS = sizeof kActions / sizeof *kActions };
static bool g_fixed[ACTIONS]; /* hd2vr.ini names the key */

/* The game's name for a key: its place on the board (a scan code; a US board's letters, as the game's defaults are meant), not the
 * letter it has on this PC's layout - an AZERTY board's W is elsewhere. */
static WORD CodeOf(const char* input, int id)
{
    char n[32];
    size_t len = strlen(input);
    if (len >= sizeof n) return 0;
    for (size_t i = 0; i <= len; i++) n[i] = (char)tolower((unsigned char)input[i]);
    static const char* const kRows[] = {"\x02" "1234567890-=", "\x10" "qwertyuiop[]", "\x1E" "asdfghjkl;'`", "\x2B" "\\zxcvbnm,./"};
    if (len == 1)
        for (const char* row : kRows)
            if (const char* at = strchr(row + 1, n[0])) return (WORD)(KEY_SCAN | (row[0] + (at - row - 1)));
    static const struct { const char* name; WORD code; } kNames[] = {
        {"mousebuttonleft", VK_LBUTTON}, {"mousebuttonright", VK_RBUTTON}, {"mousebuttonmiddle", VK_MBUTTON}, {"mousebutton4", VK_XBUTTON1}, {"mousebutton5", VK_XBUTTON2},
        {"mouse1", VK_LBUTTON}, {"mouse2", VK_RBUTTON}, {"mouse3", VK_MBUTTON}, {"mouse4", VK_XBUTTON1}, {"mouse5", VK_XBUTTON2},
        {"mousebuttonextra1", VK_XBUTTON1}, {"mousebuttonextra2", VK_XBUTTON2},
        {"escape", KEY_SCAN | 0x01}, {"esc", KEY_SCAN | 0x01}, {"backspace", KEY_SCAN | 0x0E}, {"tab", KEY_SCAN | 0x0F}, {"enter", KEY_SCAN | 0x1C}, {"left ctrl", KEY_SCAN | 0x1D},
        {"left control", KEY_SCAN | 0x1D}, {"ctrl", KEY_SCAN | 0x1D}, {"left shift", KEY_SCAN | 0x2A}, {"shift", KEY_SCAN | 0x2A}, {"right shift", KEY_SCAN | 0x36}, {"left alt", KEY_SCAN | 0x38},
        {"alt", KEY_SCAN | 0x38}, {"space", KEY_SCAN | 0x39}, {"caps lock", KEY_SCAN | 0x3A}, {"f1", KEY_SCAN | 0x3B}, {"f2", KEY_SCAN | 0x3C}, {"f3", KEY_SCAN | 0x3D}, {"f4", KEY_SCAN | 0x3E},
        {"f5", KEY_SCAN | 0x3F}, {"f6", KEY_SCAN | 0x40}, {"f7", KEY_SCAN | 0x41}, {"f8", KEY_SCAN | 0x42}, {"f9", KEY_SCAN | 0x43}, {"f10", KEY_SCAN | 0x44}, {"f11", KEY_SCAN | 0x57}, {"f12", KEY_SCAN | 0x58},
        {"right ctrl", KEY_SCAN | KEY_EXT | 0x1D}, {"right control", KEY_SCAN | KEY_EXT | 0x1D}, {"right alt", KEY_SCAN | KEY_EXT | 0x38}, {"alt gr", KEY_SCAN | KEY_EXT | 0x38},
        {"up", KEY_SCAN | KEY_EXT | 0x48}, {"left", KEY_SCAN | KEY_EXT | 0x4B}, {"right", KEY_SCAN | KEY_EXT | 0x4D}, {"down", KEY_SCAN | KEY_EXT | 0x50},
        {"home", KEY_SCAN | KEY_EXT | 0x47}, {"page up", KEY_SCAN | KEY_EXT | 0x49}, {"end", KEY_SCAN | KEY_EXT | 0x4F}, {"page down", KEY_SCAN | KEY_EXT | 0x51},
        {"insert", KEY_SCAN | KEY_EXT | 0x52}, {"delete", KEY_SCAN | KEY_EXT | 0x53}, {"numpad enter", KEY_SCAN | KEY_EXT | 0x1C}, {"num enter", KEY_SCAN | KEY_EXT | 0x1C},
        {"numpad 7", KEY_SCAN | 0x47}, {"numpad 8", KEY_SCAN | 0x48}, {"numpad 9", KEY_SCAN | 0x49}, {"numpad 4", KEY_SCAN | 0x4B}, {"numpad 5", KEY_SCAN | 0x4C}, {"numpad 6", KEY_SCAN | 0x4D},
        {"numpad 1", KEY_SCAN | 0x4F}, {"numpad 2", KEY_SCAN | 0x50}, {"numpad 3", KEY_SCAN | 0x51}, {"numpad 0", KEY_SCAN | 0x52}, {"numpad +", KEY_SCAN | 0x4E}, {"numpad -", KEY_SCAN | 0x4A},
    };
    for (const auto& k : kNames) if (!strcmp(n, k.name)) return k.code;
    return id > 0 && id < 0x80 ? (WORD)(KEY_SCAN | id) : 0; /* a name of another board (the game writes the key's place too) */
}
static int HowOf(const char* t)
{
    static const struct { const char* name; int how; } kHow[] = {{"Press", HOW_PRESS}, {"Hold", HOW_HOLD}, {"Tap", HOW_TAP}, {"DoubleTap", HOW_DOUBLE}, {"LongPress", HOW_LONG}, {"LongHold", HOW_LONG},
        {"RepeatInterval", HOW_PRESS}, {"Release", HOW_TAP}};
    for (const auto& h : kHow) if (!_stricmp(t, h.name)) return h.how;
    return HOW_PRESS;
}
static WORD PadOf(const char* input)
{
    static const struct { const char* name; WORD button; } kPad[] = {{"XboxUp", PAD_DUP}, {"XboxDown", PAD_DDOWN}, {"XboxLeft", PAD_DLEFT}, {"XboxRight", PAD_DRIGHT}, {"XboxStart", PAD_START}, {"XboxBack", PAD_BACK},
        {"XboxLeftThumb", PAD_LS}, {"XboxRightThumb", PAD_RS}, {"XboxLeftShoulder", PAD_LB}, {"XboxRightShoulder", PAD_RB}, {"XboxA", PAD_A}, {"XboxB", PAD_B}, {"XboxX", PAD_X}, {"XboxY", PAD_Y}};
    for (const auto& p : kPad) if (!_stricmp(input, p.name)) return p.button;
    return 0;
}

/* ---- the file: groups = { action = [ { field = value ... } ... ] ... }, with or without commas and quotes, // comments ---- */
struct Reader
{
    const char* p;
    const char* end;
    char tok[64];
    /* a word, or one of { } [ ] = (tok empty: the end) */
    bool Next()
    {
        for (;;)
        {
            while (p < end && (isspace((unsigned char)*p) || *p == ',')) p++;
            if (p + 1 < end && p[0] == '/' && p[1] == '/') { while (p < end && *p != '\n') p++; continue; }
            break;
        }
        tok[0] = 0;
        if (p >= end) return false;
        size_t n = 0;
        if (strchr("{}[]=", *p)) { tok[0] = *p++; tok[1] = 0; return true; }
        if (*p == '"') { for (p++; p < end && *p != '"'; p++) if (n + 1 < sizeof tok) tok[n++] = *p; if (p < end) p++; tok[n] = 0; if (!n) { tok[0] = ' '; tok[1] = 0; } return true; }
        while (p < end && !isspace((unsigned char)*p) && !strchr("{}[]=,", *p)) { if (n + 1 < sizeof tok) tok[n++] = *p; p++; }
        tok[n] = 0;
        return true;
    }
    bool Is(char c) const { return tok[0] == c && !tok[1]; }
    /* past the value that begins with tok */
    void Skip() { int depth = 0; do { if (Is('{') || Is('[')) depth++; else if (Is('}') || Is(']')) depth--; } while (depth > 0 && Next()); }
};

static void ReadAction(Reader& r, const Action& a, Key* key)
{
    Key best;
    int rank = 100;
    WORD pad = 0;
    uint8_t padHow = 0;
    /* (tok is the list's '[') */
    while (r.Next() && !r.Is(']'))
    {
        if (!r.Is('{')) continue;
        char device[32] = "", input[64] = "", how[32] = "";
        int id = 0;
        while (r.Next() && !r.Is('}'))
        {
            char field[64];
            strcpy(field, r.tok);
            if (!r.Next() || !r.Is('=') || !r.Next()) break;
            if (r.Is('{') || r.Is('[')) { r.Skip(); continue; }
            if (!strcmp(field, "device_type")) snprintf(device, sizeof device, "%.31s", r.tok);
            else if (!strcmp(field, "input")) snprintf(input, sizeof input, "%s", r.tok);
            else if (!strcmp(field, "trigger")) snprintf(how, sizeof how, "%.31s", r.tok);
            else if (!strcmp(field, "fixed_layout_id")) id = atoi(r.tok);
        }
        if (!strcmp(device, "PadXBOX") && !pad) { pad = PadOf(input); padHow = (uint8_t)HowOf(how); }
        if (strcmp(device, "Keyboard") && strcmp(device, "Mouse")) continue;
        Key k;
        k.code = CodeOf(input, id);
        k.how = (uint8_t)HowOf(how);
        if (!k.code) { LOG("keys: %s.%s: the key \"%s\" is not one the mod knows", a.group, a.name, input); continue; }
        if (k.how < rank) { rank = k.how; best = k; }
    }
    best.pad = pad;
    best.padHow = padHow;
    *key = best;
}

static uint64_t g_stamp;
static bool FilePath(wchar_t* path)
{
    wchar_t dir[MAX_PATH] = L"";
    DWORD n = GetEnvironmentVariableW(L"HELLFORGE_CLOUD_DIR", dir, MAX_PATH);
    if (!n || n >= MAX_PATH - 24) return false;
    swprintf(path, MAX_PATH, L"%ls\\input_settings.config", dir);
    return true;
}

static void Describe(char* out, size_t size, const Key& k)
{
    static const char* kHow[] = {"", " held", " tapped", " twice", " long"};
    if (!k.code) { snprintf(out, size, k.pad ? "pad %04x" : "none", k.pad); return; }
    if (!(k.code & KEY_SCAN)) { snprintf(out, size, "mouse%d%s", k.code == VK_LBUTTON ? 1 : k.code == VK_RBUTTON ? 2 : k.code == VK_MBUTTON ? 3 : k.code == VK_XBUTTON1 ? 4 : 5, kHow[k.how]); return; }
    static const char* const kTold[] = {"w", "a", "s", "d", "1", "2", "3", "4", "q", "e", "r", "t", "f", "g", "z", "x", "c", "v", "b", "space", "left shift", "left ctrl", "left alt", "up", "down", "left", "right", "escape", "tab", "caps lock"};
    for (const char* name : kTold)
        if (CodeOf(name, 0) == k.code) { snprintf(out, size, "%s%s", name, kHow[k.how]); return; }
    snprintf(out, size, "key %02x%s", k.code & 0xFF, kHow[k.how]);
}

void BindsLoad()
{
    wchar_t path[MAX_PATH];
    char* text = NULL;
    DWORD size = 0;
    WIN32_FILE_ATTRIBUTE_DATA info = {};
    bool file = FilePath(path) && GetFileAttributesExW(path, GetFileExInfoStandard, &info);
    uint64_t stamp = file ? (((uint64_t)info.ftLastWriteTime.dwHighDateTime << 32) | info.ftLastWriteTime.dwLowDateTime) ^ info.nFileSizeLow : 1;
    if (stamp == g_stamp) return;
    g_stamp = stamp;
    if (file)
    {
        HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
        if (f != INVALID_HANDLE_VALUE)
        {
            DWORD want = GetFileSize(f, NULL);
            if (want < 1 << 20 && (text = (char*)malloc(want + 1)) && !ReadFile(f, text, want, &size, NULL)) size = 0;
            CloseHandle(f);
        }
    }
    Key keys[ACTIONS];
    bool own[ACTIONS] = {};
    for (int i = 0; i < ACTIONS; i++)
    {
        keys[i].code = CodeOf(kActions[i].input, 0);
        keys[i].how = kActions[i].how;
        keys[i].pad = kActions[i].pad;
        keys[i].padHow = kActions[i].padHow;
    }
    Reader r = {text, text + size, ""};
    while (text && r.Next())
    {
        char group[64];
        strcpy(group, r.tok);
        if (!r.Next() || !r.Is('=') || !r.Next()) break;
        if (!r.Is('{')) { r.Skip(); continue; }
        while (r.Next() && !r.Is('}'))
        {
            char name[64];
            strcpy(name, r.tok);
            if (!r.Next() || !r.Is('=') || !r.Next()) break;
            int a = -1;
            if (r.Is('['))
                for (int i = 0; i < ACTIONS && a < 0; i++) if (!strcmp(kActions[i].group, group) && !strcmp(kActions[i].name, name)) a = i;
            if (a < 0) { r.Skip(); continue; }
            ReadAction(r, kActions[a], &keys[a]);
            own[a] = true;
        }
    }
    free(text);
    char line[1200];
    int n = snprintf(line, sizeof line, "keys: %s:", file ? "the game's, with your own changes (*)" : "the game's defaults (no file of your own)");
    for (int i = 0; i < ACTIONS; i++)
    {
        if (!g_fixed[i]) g_cfg.*kActions[i].key = keys[i];
        char k[40];
        Describe(k, sizeof k, g_cfg.*kActions[i].key);
        if (n < (int)sizeof line - 80) n += snprintf(line + n, sizeof line - (size_t)n, " %s%s=%s,", kActions[i].ini, g_fixed[i] ? "(hd2vr.ini)" : own[i] ? "*" : "", k);
    }
    if (n > 0 && line[n - 1] == ',') line[n - 1] = 0;
    LOG("%s", line);
}

/* hd2vr.ini's [keys]: auto (or nothing) is the game's */
void BindsFromIni(const char* (*text)(const char* section, const char* key))
{
    for (int i = 0; i < ACTIONS; i++)
    {
        const char* t = text("keys", kActions[i].ini);
        if (!t[0] || !_stricmp(t, "auto")) continue;
        Key k;
        k.code = _stricmp(t, "none") ? CodeOf(t, 0) : 0;
        if (!k.code && _stricmp(t, "none")) { LOG("settings: unknown key name \"%s\" for %s: the game's own", t, kActions[i].ini); continue; }
        k.how = kActions[i].how;
        g_cfg.*kActions[i].key = k;
        g_fixed[i] = true;
    }
}
