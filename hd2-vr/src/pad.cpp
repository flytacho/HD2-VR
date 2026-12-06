/* A virtual gamepad for the game's menus.
 *
 * The game reads gamepads through XInput (xinput1_4.dll is in its process). Its war table, loadout, drop zone and
 * other menus are made for a gamepad: a cursor on the left stick, A to pick, B back, bumpers for tabs. So in menus the
 * Touch controllers become an Xbox pad: XInputGetState for a free pad slot answers with them (the first slot the real
 * XInput reports empty). Once shown the pad stays connected (idle, all zero) so the game never sees it unplugged; in play
 * the keyboard and mouse emulation drives the game and it switches back to them on their first input. */
#include "common.h"
#include <xinput.h>

typedef DWORD(WINAPI* GetStateFn)(DWORD index, XINPUT_STATE* state);
typedef DWORD(WINAPI* GetCapsFn)(DWORD index, DWORD flags, XINPUT_CAPABILITIES* caps);

static GetStateFn g_getState[3], g_getStateEx[3];
static GetCapsFn g_getCaps[3];
static volatile LONG g_installed;
static volatile LONG g_polls, g_served;
static volatile LONG64 g_lastPollMs;
static volatile LONG g_slot = -1;      /* the pad slot we answer for */
static volatile LONG g_connected;      /* a PadSet happened: the pad exists from then on */
static SRWLOCK g_lock = SRWLOCK_INIT;
static XINPUT_GAMEPAD g_state;
static DWORD g_packet;

static bool Serve(DWORD index, DWORD real, XINPUT_STATE* out)
{
    InterlockedIncrement(&g_polls);
    InterlockedExchange64(&g_lastPollMs, (LONG64)GetTickCount64());
    if (!g_connected || !out || index > 3) return false;
    LONG slot = g_slot;
    if (slot < 0 && real != ERROR_SUCCESS)
    {
        InterlockedCompareExchange(&g_slot, (LONG)index, -1);
        slot = g_slot;
        if (slot == (LONG)index) LOG("pad: the virtual gamepad is pad %lu (the menus' controls)", index + 1);
    }
    if (slot != (LONG)index) return false;
    AcquireSRWLockShared(&g_lock);
    out->dwPacketNumber = g_packet;
    out->Gamepad = g_state;
    ReleaseSRWLockShared(&g_lock);
    InterlockedIncrement(&g_served);
    return true;
}

#define DETOURS(n)                                                                                                       \
    static DWORD WINAPI GetState##n(DWORD index, XINPUT_STATE* state)                                                     \
    {                                                                                                                     \
        DWORD r = g_getState[n](index, state);                                                                            \
        return Serve(index, r, state) ? ERROR_SUCCESS : r;                                                                \
    }                                                                                                                     \
    static DWORD WINAPI GetStateEx##n(DWORD index, XINPUT_STATE* state)                                                   \
    {                                                                                                                     \
        DWORD r = g_getStateEx[n](index, state);                                                                          \
        return Serve(index, r, state) ? ERROR_SUCCESS : r;                                                                \
    }                                                                                                                     \
    static DWORD WINAPI GetCaps##n(DWORD index, DWORD flags, XINPUT_CAPABILITIES* caps)                                   \
    {                                                                                                                     \
        DWORD r = g_getCaps[n](index, flags, caps);                                                                       \
        if (r == ERROR_SUCCESS || !g_connected || !caps || (LONG)index != g_slot) return r;                              \
        memset(caps, 0, sizeof *caps);                                                                                    \
        caps->Type = XINPUT_DEVTYPE_GAMEPAD;                                                                              \
        caps->SubType = XINPUT_DEVSUBTYPE_GAMEPAD;                                                                        \
        caps->Gamepad.wButtons = 0xF3FF;                                                                                  \
        caps->Gamepad.bLeftTrigger = caps->Gamepad.bRightTrigger = 0xFF;                                                  \
        caps->Gamepad.sThumbLX = caps->Gamepad.sThumbLY = caps->Gamepad.sThumbRX = caps->Gamepad.sThumbRY = (SHORT)0xFFC0; \
        return ERROR_SUCCESS;                                                                                             \
    }
DETOURS(0)
DETOURS(1)
DETOURS(2)

void PadTryInstall(HfMod* mod)
{
    static double next;
    if (g_installed || NowSeconds() < next) return;
    next = NowSeconds() + 2.0;
    static const wchar_t* dlls[3] = {L"xinput1_4.dll", L"xinput1_3.dll", L"xinput9_1_0.dll"};
    static const GetStateFn states[3] = {GetState0, GetState1, GetState2};
    static const GetStateFn statesEx[3] = {GetStateEx0, GetStateEx1, GetStateEx2};
    static const GetCapsFn caps[3] = {GetCaps0, GetCaps1, GetCaps2};
    int hooked = 0;
    for (int i = 0; i < 3; i++)
    {
        HMODULE m = GetModuleHandleW(dlls[i]);
        if (!m) continue;
        FARPROC gs = GetProcAddress(m, "XInputGetState");
        FARPROC gx = GetProcAddress(m, (LPCSTR)(uintptr_t)100); /* XInputGetStateEx (the guide button) */
        FARPROC gc = GetProcAddress(m, "XInputGetCapabilities");
        if (gs && !g_hf->hook_ex(mod, (uintptr_t)gs, (void*)states[i], (void**)&g_getState[i], 0)) hooked++;
        if (gx && gx != gs && !g_hf->hook_ex(mod, (uintptr_t)gx, (void*)statesEx[i], (void**)&g_getStateEx[i], 0)) hooked++;
        if (gc && !g_hf->hook_ex(mod, (uintptr_t)gc, (void*)caps[i], (void**)&g_getCaps[i], 0)) hooked++;
        LOG("pad: %ls hooked (%d functions)", dlls[i], hooked);
    }
    if (hooked) InterlockedExchange(&g_installed, 1);
}

/* (with no pad connected the game looks only every few seconds; once one is, every frame) */
bool PadPolled() { return g_installed && g_lastPollMs && GetTickCount64() - (ULONGLONG)g_lastPollMs < 8000; }

/* Buttons of play, for what the player has bound to a gamepad only (and where the game listens to one only). */
static struct { WORD button; bool held; double until, againAt, ms; } g_play[16];
void PadButton(WORD buttons, bool down, int ms, bool twice)
{
    double now = NowSeconds();
    for (int i = 0; i < 16; i++)
    {
        if (!(buttons & (1 << i))) continue;
        g_play[i].button = (WORD)(1 << i);
        if (ms) { g_play[i].until = now + ms / 1000.0; g_play[i].againAt = twice ? g_play[i].until + 0.07 : 0; g_play[i].ms = ms; }
        else g_play[i].held = down;
    }
}
WORD PadButtons()
{
    double now = NowSeconds();
    WORD b = 0;
    for (auto& p : g_play)
    {
        if (p.againAt > 0 && now >= p.againAt) { p.until = now + p.ms / 1000.0; p.againAt = 0; }
        if (p.held || now < p.until) b |= p.button;
    }
    return b;
}

void PadSet(const PadState& s)
{
    XINPUT_GAMEPAD g = {};
    g.wButtons = s.buttons;
    g.bLeftTrigger = s.lt;
    g.bRightTrigger = s.rt;
    g.sThumbLX = s.lx;
    g.sThumbLY = s.ly;
    g.sThumbRX = s.rx;
    g.sThumbRY = s.ry;
    AcquireSRWLockExclusive(&g_lock);
    if (memcmp(&g, &g_state, sizeof g) != 0) { g_state = g; g_packet++; }
    ReleaseSRWLockExclusive(&g_lock);
    if (!g_connected) { InterlockedExchange(&g_connected, 1); LOG("pad: the virtual gamepad is connected"); }
}

void PadStats()
{
    LONG polls = InterlockedExchange(&g_polls, 0), served = InterlockedExchange(&g_served, 0);
    if (g_installed) LOG("pad: the game read XInput %ld times in 10 s; %ld answered by the virtual pad (slot %ld)", polls, served, g_slot + 1);
}
