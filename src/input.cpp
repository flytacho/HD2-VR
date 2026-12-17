/* Keyboard and mouse emulation into the game with SendInput (scancodes for keys; the game reads raw input).
 * Nothing is sent unless the game's window is in front, and every held key is let go the moment it is not, so a key
 * can never stay down in another program. Nor while Alt is down - FocusThread holds it to bring the game's window to
 * the front: the 0.20 test's title Enter went in with it, and Alt+Enter is the game's own switch to borderless
 * fullscreen, where it draws at its set resolution whatever the window's size (1440 square that whole session). */
#include "common.h"

struct Held { WORD vk; bool down; double releaseAt; double againAt; int ms; }; /* releaseAt: NowSeconds() of a tap's end, 0 none */
static Held g_keys[48];
static int g_keyCount;
static bool g_focused;
static double g_focusedAt;
static volatile LONG g_focusBusy; /* FocusThread at work (it holds Alt for a moment) */

bool GameFocused()
{
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    return pid == GetCurrentProcessId();
}

/* HellForge's sandbox runs the game at Windows' low integrity, and Windows then drops what SendInput sends, without an
 * error: the lab's sandboxed Helldiver neither walked nor turned (menus worked: the virtual pad is in the game itself). Nor does
 * it reach the headset: Virtual Desktop's shared memory and events are refused to it (access denied), and the OpenXR runtime
 * then says there is no headset (XR_ERROR_FORM_FACTOR_UNAVAILABLE; notice.cpp says it on the monitor). */
bool InputSandboxed()
{
    static int known = -1;
    if (known >= 0) return known == 1;
    typedef BOOL(WINAPI * InfoFn)(HANDLE, TOKEN_INFORMATION_CLASS, LPVOID, DWORD, PDWORD);
    HMODULE m = GetModuleHandleW(L"advapi32.dll");
    InfoFn info = m ? (InfoFn)(void*)GetProcAddress(m, "GetTokenInformation") : NULL;
    alignas(8) BYTE label[64];
    DWORD size = 0;
    known = 0;
    if (info && info((HANDLE)(LONG_PTR)-4 /* this process's token */, TokenIntegrityLevel, label, sizeof label, &size))
    {
        const SID* sid = (const SID*)((TOKEN_MANDATORY_LABEL*)label)->Label.Sid;
        known = sid->SubAuthority[sid->SubAuthorityCount - 1] < SECURITY_MANDATORY_MEDIUM_RID;
    }
    if (known) LOG("input: the game is SANDBOXED: Windows drops the keys and the mouse the mod sends, so menus work and missions do not. HellForge's Settings: Sandbox off");
    return known == 1;
}

static bool IsMouse(WORD vk) { return vk == VK_LBUTTON || vk == VK_RBUTTON || vk == VK_MBUTTON || vk == VK_XBUTTON1 || vk == VK_XBUTTON2; }

static void Send(WORD vk, bool down)
{
    INPUT in = {};
    if (IsMouse(vk))
    {
        in.type = INPUT_MOUSE;
        switch (vk)
        {
        case VK_LBUTTON: in.mi.dwFlags = down ? MOUSEEVENTF_LEFTDOWN : MOUSEEVENTF_LEFTUP; break;
        case VK_RBUTTON: in.mi.dwFlags = down ? MOUSEEVENTF_RIGHTDOWN : MOUSEEVENTF_RIGHTUP; break;
        case VK_MBUTTON: in.mi.dwFlags = down ? MOUSEEVENTF_MIDDLEDOWN : MOUSEEVENTF_MIDDLEUP; break;
        default:
            in.mi.dwFlags = down ? MOUSEEVENTF_XDOWN : MOUSEEVENTF_XUP;
            in.mi.mouseData = vk == VK_XBUTTON1 ? XBUTTON1 : XBUTTON2;
        }
    }
    else
    {
        in.type = INPUT_KEYBOARD;
        UINT sc = vk & KEY_SCAN ? (vk & 0xFF) | (vk & KEY_EXT ? 0xE000 : 0) : MapVirtualKeyW(vk, MAPVK_VK_TO_VSC_EX);
        in.ki.wScan = (WORD)(sc & 0xFF);
        in.ki.dwFlags = KEYEVENTF_SCANCODE | (down ? 0 : KEYEVENTF_KEYUP);
        bool extended = (sc & 0xFF00) == 0xE000 || vk == VK_UP || vk == VK_DOWN || vk == VK_LEFT || vk == VK_RIGHT ||
            vk == VK_RCONTROL || vk == VK_RMENU || vk == VK_INSERT || vk == VK_DELETE || vk == VK_HOME || vk == VK_END ||
            vk == VK_PRIOR || vk == VK_NEXT;
        if (extended) in.ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
    }
    SendInput(1, &in, sizeof in);
}

static Held* Find(WORD vk, bool add)
{
    for (int i = 0; i < g_keyCount; i++)
        if (g_keys[i].vk == vk) return &g_keys[i];
    if (!add || g_keyCount >= 48) return NULL;
    g_keys[g_keyCount] = {vk, false, 0, 0, 0};
    return &g_keys[g_keyCount++];
}

void InputHold(WORD vk, bool down)
{
    if (vk == 0) return;
    Held* k = Find(vk, down);
    if (!k || k->releaseAt > 0) return; /* a tap in progress owns it */
    if (down && !g_focused) return;
    if (k->down != down) { Send(vk, down); k->down = down; }
}

void InputTap(WORD vk, int ms)
{
    if (vk == 0 || !g_focused) return;
    Held* k = Find(vk, true);
    if (!k) return;
    if (!k->down) { Send(vk, true); k->down = true; }
    k->releaseAt = NowSeconds() + ms / 1000.0;
}

void InputHold(const Key& key, bool down)
{
    if (key.code) InputHold(key.code, down);
    else if (key.pad) PadButton(key.pad, down);
}

void InputTap(const Key& key, int ms)
{
    if (!key.code) { if (key.pad) PadButton(key.pad, true, key.padHow == HOW_LONG ? 700 : ms, key.padHow == HOW_DOUBLE); return; }
    InputTap(key.code, key.how == HOW_LONG ? 700 : ms);
    Held* k = Find(key.code, false);
    if (k && key.how == HOW_DOUBLE) { k->ms = ms; k->againAt = NowSeconds() + ms / 1000.0 + 0.07; }
}

void InputMouse(int dx, int dy)
{
    if (!g_focused || (dx == 0 && dy == 0)) return;
    INPUT in = {};
    in.type = INPUT_MOUSE;
    in.mi.dx = dx;
    in.mi.dy = dy;
    in.mi.dwFlags = MOUSEEVENTF_MOVE;
    SendInput(1, &in, sizeof in);
}

void InputWheel(int steps)
{
    if (!g_focused || steps == 0) return;
    INPUT in = {};
    in.type = INPUT_MOUSE;
    in.mi.dwFlags = MOUSEEVENTF_WHEEL;
    in.mi.mouseData = (DWORD)(steps * WHEEL_DELTA);
    SendInput(1, &in, sizeof in);
}

void InputReleaseAll()
{
    for (int i = 0; i < g_keyCount; i++)
        if (g_keys[i].down) { Send(g_keys[i].vk, false); g_keys[i].down = false; g_keys[i].releaseAt = g_keys[i].againAt = 0; }
}

void InputUpdate()
{
    double now = NowSeconds();
    /* (Alt that is the mod's own - the game's dive, by default - is not someone's Alt+Tab) */
    static double ownAlt = -1;
    for (int i = 0; i < g_keyCount; i++)
        if (g_keys[i].down && (g_keys[i].vk == (KEY_SCAN | 0x38) || g_keys[i].vk == (KEY_SCAN | KEY_EXT | 0x38) || g_keys[i].vk == VK_LMENU || g_keys[i].vk == VK_RMENU)) ownAlt = now;
    bool focused = GameFocused() && !g_focusBusy && (now - ownAlt < 0.2 || !(GetAsyncKeyState(VK_MENU) & 0x8000));
    if (!focused && g_focused) InputReleaseAll();
    if (focused && !g_focused) g_focusedAt = now;
    g_focused = focused;
    for (int i = 0; i < g_keyCount; i++)
        if (g_keys[i].releaseAt > 0 && now >= g_keys[i].releaseAt)
        {
            if (g_keys[i].down) Send(g_keys[i].vk, false);
            g_keys[i].down = false;
            g_keys[i].releaseAt = 0;
        }
        else if (g_keys[i].againAt > 0 && now >= g_keys[i].againAt) { g_keys[i].againAt = 0; InputTap(g_keys[i].vk, g_keys[i].ms); }
}

bool InputSettled() { return g_focused && NowSeconds() - g_focusedAt > 0.5; }

WORD ParseKey(const char* name, WORD fallback)
{
    if (!name || !name[0]) return fallback;
    char n[32];
    size_t len = strlen(name);
    if (len >= sizeof n) return fallback;
    for (size_t i = 0; i <= len; i++) n[i] = (char)tolower((unsigned char)name[i]);
    if (len == 1 && ((n[0] >= 'a' && n[0] <= 'z') || (n[0] >= '0' && n[0] <= '9'))) return (WORD)toupper((unsigned char)n[0]);
    struct Named { const char* name; WORD vk; };
    static const Named names[] = {
        {"space", VK_SPACE}, {"tab", VK_TAB}, {"escape", VK_ESCAPE}, {"esc", VK_ESCAPE}, {"enter", VK_RETURN},
        {"left shift", VK_LSHIFT}, {"shift", VK_LSHIFT}, {"right shift", VK_RSHIFT}, {"left ctrl", VK_LCONTROL},
        {"ctrl", VK_LCONTROL}, {"left control", VK_LCONTROL}, {"right ctrl", VK_RCONTROL}, {"left alt", VK_LMENU},
        {"alt", VK_LMENU}, {"right alt", VK_RMENU}, {"up", VK_UP}, {"down", VK_DOWN}, {"left", VK_LEFT},
        {"right", VK_RIGHT}, {"backspace", VK_BACK}, {"caps lock", VK_CAPITAL}, {"mouse1", VK_LBUTTON},
        {"mouse2", VK_RBUTTON}, {"mouse3", VK_MBUTTON}, {"mouse4", VK_XBUTTON1}, {"mouse5", VK_XBUTTON2},
        {"mousebutton4", VK_XBUTTON1}, {"mousebutton5", VK_XBUTTON2}, {"none", 0},
    };
    for (const auto& k : names)
        if (strcmp(n, k.name) == 0) return k.vk;
    if (n[0] == 'f' && n[1] >= '1' && n[1] <= '9')
    {
        int f = atoi(n + 1);
        if (f >= 1 && f <= 12) return (WORD)(VK_F1 + f - 1);
    }
    LOG("settings: unknown key name \"%s\"; keeping the default", name);
    return fallback;
}

/* ---- the game's window in front ----
 *
 * 0.7 lost the window now and then: the left stick click toggles sprint (Shift), and five Shift presses in a row open
 * Windows' Sticky Keys question, which takes the keyboard focus - the game stops getting input and the player has to
 * reach for the mouse. The accessibility shortcuts (five Shift taps, Right Shift held 8 s, Num Lock held 5 s) are off
 * for the session (restored at its end; never saved to the user's profile). And when anything else takes the front
 * while a controller is being used in the headset, the game's window is brought back. */

static STICKYKEYS g_stickySaved = {sizeof(STICKYKEYS)};
static FILTERKEYS g_filterSaved = {sizeof(FILTERKEYS)};
static TOGGLEKEYS g_toggleSaved = {sizeof(TOGGLEKEYS)};
static bool g_accessSaved;

/* The user's own flags as Windows keeps them (HKCU\Control Panel\Accessibility\...\Flags), when this logon's differ only
 * by the shortcut bits a session turned off: a session that crashed (0.17's lab) never gave them back, and the next
 * one would have saved them off. RegGetValueW from advapi32, which the game always has loaded. */
static void PreferSavedFlags(DWORD& now, const wchar_t* key, DWORD shortcutBits)
{
    typedef LONG(WINAPI * GetFn)(HKEY, LPCWSTR, LPCWSTR, DWORD, LPDWORD, PVOID, LPDWORD);
    HMODULE m = GetModuleHandleW(L"advapi32.dll");
    GetFn get = m ? (GetFn)(void*)GetProcAddress(m, "RegGetValueW") : NULL;
    wchar_t text[32] = L"";
    DWORD size = sizeof text;
    if (!get || get(HKEY_CURRENT_USER, key, L"Flags", 0x00000002 /* RRF_RT_REG_SZ */, NULL, text, &size) != ERROR_SUCCESS) return;
    DWORD saved = (DWORD)wcstoul(text, NULL, 10);
    if ((saved & shortcutBits) && !(now & shortcutBits) && (saved | shortcutBits) == (now | shortcutBits))
    {
        LOG("focus: this logon's accessibility flags %lx are the saved %lx with the shortcuts off (a session that ended badly); the saved ones come back at the end",
            now, saved);
        now = saved;
    }
}

void AccessibilityKeysOff()
{
    if (g_accessSaved) return;
    bool s = SystemParametersInfoW(SPI_GETSTICKYKEYS, sizeof g_stickySaved, &g_stickySaved, 0) != 0;
    bool f = SystemParametersInfoW(SPI_GETFILTERKEYS, sizeof g_filterSaved, &g_filterSaved, 0) != 0;
    bool t = SystemParametersInfoW(SPI_GETTOGGLEKEYS, sizeof g_toggleSaved, &g_toggleSaved, 0) != 0;
    if (!s || !f || !t) { LOG("focus: the accessibility shortcut settings could not be read; left alone"); return; }
    PreferSavedFlags(g_stickySaved.dwFlags, L"Control Panel\\Accessibility\\StickyKeys", SKF_HOTKEYACTIVE | SKF_CONFIRMHOTKEY);
    PreferSavedFlags(g_filterSaved.dwFlags, L"Control Panel\\Accessibility\\Keyboard Response", FKF_HOTKEYACTIVE | FKF_CONFIRMHOTKEY);
    PreferSavedFlags(g_toggleSaved.dwFlags, L"Control Panel\\Accessibility\\ToggleKeys", TKF_HOTKEYACTIVE | TKF_CONFIRMHOTKEY);
    g_accessSaved = true;
    STICKYKEYS sk = g_stickySaved;
    FILTERKEYS fk = g_filterSaved;
    TOGGLEKEYS tk = g_toggleSaved;
    int changed = 0;
    /* only the shortcuts, and only while the feature itself is off (someone who uses Sticky Keys keeps it) */
    if (!(sk.dwFlags & SKF_STICKYKEYSON) && (sk.dwFlags & (SKF_HOTKEYACTIVE | SKF_CONFIRMHOTKEY)))
    { sk.dwFlags &= ~(DWORD)(SKF_HOTKEYACTIVE | SKF_CONFIRMHOTKEY); changed += SystemParametersInfoW(SPI_SETSTICKYKEYS, sizeof sk, &sk, 0) != 0; }
    if (!(fk.dwFlags & FKF_FILTERKEYSON) && (fk.dwFlags & (FKF_HOTKEYACTIVE | FKF_CONFIRMHOTKEY)))
    { fk.dwFlags &= ~(DWORD)(FKF_HOTKEYACTIVE | FKF_CONFIRMHOTKEY); changed += SystemParametersInfoW(SPI_SETFILTERKEYS, sizeof fk, &fk, 0) != 0; }
    if (!(tk.dwFlags & TKF_TOGGLEKEYSON) && (tk.dwFlags & (TKF_HOTKEYACTIVE | TKF_CONFIRMHOTKEY)))
    { tk.dwFlags &= ~(DWORD)(TKF_HOTKEYACTIVE | TKF_CONFIRMHOTKEY); changed += SystemParametersInfoW(SPI_SETTOGGLEKEYS, sizeof tk, &tk, 0) != 0; }
    LOG("focus: Windows' Sticky / Filter / Toggle Keys shortcuts off for this session (%d changed; flags were %lx %lx %lx; they come back when it ends)",
        changed, g_stickySaved.dwFlags, g_filterSaved.dwFlags, g_toggleSaved.dwFlags);
    atexit(AccessibilityKeysRestore);
}

void AccessibilityKeysRestore()
{
    if (!g_accessSaved) return;
    g_accessSaved = false;
    SystemParametersInfoW(SPI_SETSTICKYKEYS, sizeof g_stickySaved, &g_stickySaved, 0);
    SystemParametersInfoW(SPI_SETFILTERKEYS, sizeof g_filterSaved, &g_filterSaved, 0);
    SystemParametersInfoW(SPI_SETTOGGLEKEYS, sizeof g_toggleSaved, &g_toggleSaved, 0);
}

static void DescribeWindow(HWND w, char* out, size_t size)
{
    char cls[64] = "", title[96] = "", exe[MAX_PATH] = "?";
    if (w) { GetClassNameA(w, cls, sizeof cls); GetWindowTextA(w, title, sizeof title); }
    DWORD pid = 0;
    if (w) GetWindowThreadProcessId(w, &pid);
    HANDLE p = pid ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid) : NULL;
    if (p)
    {
        DWORD n = sizeof exe;
        if (QueryFullProcessImageNameA(p, 0, exe, &n)) { const char* slash = strrchr(exe, 0x5C); if (slash) memmove(exe, slash + 1, strlen(slash)); }
        CloseHandle(p);
    }
    snprintf(out, size, "%s (class %s, \"%s\")", w ? exe : "nothing", cls, title);
}

/* Windows lets a background process take the front only in some cases: while the Alt key is down (pressed by us; no
 * game binding uses it alone), and with this thread's input joined to the foreground window's thread. Done on a thread
 * of its own: it waits a few milliseconds for the key to arrive, which the game thread must not. */
static bool ShellInFront(HWND w);
static HWND g_focusTarget;
static DWORD WINAPI FocusThread(void* arg)
{
    int attempt = (int)(intptr_t)arg;
    HWND game = g_focusTarget, fg = GetForegroundWindow();
    if (IsIconic(game)) ShowWindow(game, SW_RESTORE);
    if (ShellInFront(fg))
    {
        INPUT esc[2] = {};
        esc[0].type = esc[1].type = INPUT_KEYBOARD;
        esc[0].ki.wVk = esc[1].ki.wVk = VK_ESCAPE;
        esc[1].ki.dwFlags = KEYEVENTF_KEYUP;
        SendInput(2, esc, sizeof(INPUT));
        Sleep(60);
        fg = GetForegroundWindow();
    }
    DWORD me = GetCurrentThreadId(), fgThread = fg ? GetWindowThreadProcessId(fg, NULL) : 0;
    bool attached = fgThread && fgThread != me && AttachThreadInput(me, fgThread, TRUE);
    INPUT alt = {};
    alt.type = INPUT_KEYBOARD;
    alt.ki.wVk = VK_MENU;
    SendInput(1, &alt, sizeof alt);
    Sleep(15);
    BringWindowToTop(game);
    bool ok = SetForegroundWindow(game) != 0;
    alt.ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(1, &alt, sizeof alt);
    if (attached) AttachThreadInput(me, fgThread, FALSE);
    if (!ok) SwitchToThisWindow(game, TRUE);
    Sleep(200);
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    bool clicked = false;
    if (pid != GetCurrentProcessId())
    {
        /* Windows refused (0.10 log: four times after a jump list). A click on the game's window always brings it to the
         * front: the right button (the game's aim, harmless) in the middle of its visible part - only when the game's
         * window is what is under that point, so a click never lands on anything else. */
        RECT rc;
        MONITORINFO mi = {sizeof mi};
        if (GetClientRect(game, &rc) && GetMonitorInfoW(MonitorFromWindow(game, MONITOR_DEFAULTTONEAREST), &mi))
        {
            POINT tl = {0, 0}, br = {rc.right, rc.bottom};
            ClientToScreen(game, &tl);
            ClientToScreen(game, &br);
            RECT client = {tl.x, tl.y, br.x, br.y}, visible;
            if (IntersectRect(&visible, &client, &mi.rcWork))
            {
                POINT at = {(visible.left + visible.right) / 2, (visible.top + visible.bottom) / 2};
                HWND under = WindowFromPoint(at);
                if (under == game || IsChild(game, under) || GetAncestor(under, GA_ROOT) == game)
                {
                    ClipCursor(NULL);
                    SetCursorPos(at.x, at.y);
                    INPUT click[2] = {};
                    click[0].type = click[1].type = INPUT_MOUSE;
                    click[0].mi.dwFlags = MOUSEEVENTF_RIGHTDOWN;
                    click[1].mi.dwFlags = MOUSEEVENTF_RIGHTUP;
                    SendInput(1, &click[0], sizeof(INPUT));
                    Sleep(30);
                    SendInput(1, &click[1], sizeof(INPUT));
                    clicked = true;
                    Sleep(200);
                    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
                }
            }
        }
    }
    LOG("focus: bringing the game's window back (try %d): %s%s%s", attempt, pid == GetCurrentProcessId() ? "in front again" : "Windows refused",
        ok ? "" : " (SetForegroundWindow failed; SwitchToThisWindow tried)", clicked ? "; clicked its window" : "");
    InterlockedExchange(&g_focusBusy, 0);
    return 0;
}

/* The cursor kept where a click can only reach the game. 0.8 kept it inside the game's window - but the window
 * (1440 high) reaches under the taskbar of a 1080 screen, so the cursor drifted down there with the head's steering and
 * the trigger (left button) and the held aim (right button) clicked the taskbar: explorer took the front and a jump
 * list opened (0.8 log). Now: the window's part that is on the screen's work area (never the taskbar), and in play a
 * small spot in its middle (the game turns its camera from raw mouse input, which the clip does not touch). */
/* the part of the game's window the monitor shows (VR's window is taller than most), on the screen */
bool WindowVisible(RECT* client, RECT* visible)
{
    HWND game = XrGameWindow();
    POINT tl = {0, 0};
    MONITORINFO mi = {sizeof mi};
    if (!game || !GetClientRect(game, client) || client->right <= 0 || !ClientToScreen(game, &tl)) return false;
    OffsetRect(client, tl.x, tl.y);
    return GetMonitorInfoW(MonitorFromWindow(game, MONITOR_DEFAULTTONEAREST), &mi) && IntersectRect(visible, client, &mi.rcWork);
}

void CursorConfine(int mode)
{
    static int clipped;
    static double nextClip;
    static RECT lastClip;
    if (mode && XrGameWindow() && GameFocused())
    {
        /* every frame: the game clips the cursor to its whole window itself (which reaches under the taskbar), so 0.10's
         * clip every half second did not hold, and the held aim right-clicked the taskbar (0.10 log: a jump list). In play
         * the cursor is also put back in the middle each frame. */
        if (NowSeconds() < nextClip && clipped == mode)
        {
            RECT now;
            if (GetClipCursor(&now) && !EqualRect(&now, &lastClip)) ClipCursor(&lastClip);
            if (mode == 2)
            {
                POINT p;
                LONG cx = (lastClip.left + lastClip.right) / 2, cy = (lastClip.top + lastClip.bottom) / 2;
                if (GetCursorPos(&p) && (p.x != cx || p.y != cy)) SetCursorPos(cx, cy);
            }
            return;
        }
        nextClip = NowSeconds() + 0.5;
        RECT client, visible;
        if (!WindowVisible(&client, &visible)) return;
        InflateRect(&visible, -16, -16);
        if (visible.right <= visible.left || visible.bottom <= visible.top) return;
        RECT clip = visible;
        if (mode == 2)
        {
            LONG cx = (visible.left + visible.right) / 2, cy = (visible.top + visible.bottom) / 2;
            clip = {cx - 8, cy - 8, cx + 8, cy + 8};
        }
        ClipCursor(&clip);
        lastClip = clip;
        if (clipped != mode)
            LOG("cursor: kept %s (%ld,%ld - %ld,%ld)", mode == 2 ? "in the middle of the game's window" : "on the visible part of the game's window",
                clip.left, clip.top, clip.right, clip.bottom);
        clipped = mode;
    }
    else if (clipped)
    {
        ClipCursor(NULL);
        clipped = 0;
    }
}

/* A shell popup in front (the Start menu, a jump list, the taskbar): Escape closes it before the game takes the front. */
static bool ShellInFront(HWND w)
{
    char cls[64] = "";
    if (!w) return false;
    GetClassNameA(w, cls, sizeof cls);
    return !strcmp(cls, "Shell_TrayWnd") || !strcmp(cls, "Windows.UI.Core.CoreWindow") || !strcmp(cls, "Shell_SecondaryTrayWnd") ||
        !strcmp(cls, "NotifyIconOverflowWindow") || !strcmp(cls, "TaskListThumbnailWnd") || !strcmp(cls, "Progman") || !strcmp(cls, "WorkerW");
}

void FocusKeep(bool controllerUsed)
{
    static HWND lastForeign;
    static double nextTry;
    static int tries;
    HWND fg = GetForegroundWindow();
    if (GameFocused()) { lastForeign = NULL; tries = 0; return; }
    if (fg != lastForeign)
    {
        lastForeign = fg;
        char what[256];
        DescribeWindow(fg, what, sizeof what);
        LOG("focus: the game's window is not in front: %s is", what);
    }
    if (!g_cfg.keepFocus || !controllerUsed || NowSeconds() < nextTry || g_focusBusy) return;
    nextTry = NowSeconds() + 1.5;
    HWND game = XrGameWindow();
    if (!game || !IsWindow(game)) return;
    tries++;
    g_focusTarget = game;
    InterlockedExchange(&g_focusBusy, 1);
    HANDLE t = CreateThread(NULL, 0, FocusThread, (void*)(intptr_t)tries, 0, NULL);
    if (t) CloseHandle(t);
    else InterlockedExchange(&g_focusBusy, 0);
}
