/* Pictures for a report (F12): what the game draws, what the second view holds (the right eye, or the ship around a menu's
 * screen) and the HUD's bands, as BMPs beside the session's log. With pictures=1 in hd2vr.ini also by itself, once
 * in each place: the ship, the war table, the loadout, the first mission. */
#include "common.h"

static wchar_t g_dir[MAX_PATH];
static const wchar_t* Dir()
{
    if (!g_dir[0])
    {
        /* beside the session's logs */
        const char* logs = g_hf->size >= offsetof(HfApi, logs_folder) + sizeof g_hf->logs_folder && g_hf->logs_folder ? g_hf->logs_folder(g_mod) : NULL;
        if (!logs || !logs[0] || !MultiByteToWideChar(CP_UTF8, 0, logs, -1, g_dir, MAX_PATH)) wcscpy(g_dir, g_modDir);
    }
    return g_dir;
}

/* RGBA pixels as a 32-bit BMP, their alpha kept */
void PictureWrite(const char* name, const uint8_t* rgba, int w, int h, int pitch, int number)
{
    wchar_t p[MAX_PATH];
    swprintf(p, MAX_PATH, L"%ls\\%hs-%d.bmp", Dir(), name, number);
    size_t size = (size_t)w * h * 4;
    uint8_t* img = (uint8_t*)malloc(size);
    HANDLE f = img ? CreateFileW(p, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL) : INVALID_HANDLE_VALUE;
    if (f != INVALID_HANDLE_VALUE)
    {
        uint8_t hdr[54] = {'B', 'M'};
        uint32_t all = 54 + (uint32_t)size, off = 54, info = 40;
        int32_t up = -h;
        uint16_t planes = 1, bpp = 32;
        memcpy(hdr + 2, &all, 4); memcpy(hdr + 10, &off, 4); memcpy(hdr + 14, &info, 4); memcpy(hdr + 18, &w, 4); memcpy(hdr + 22, &up, 4);
        memcpy(hdr + 26, &planes, 2); memcpy(hdr + 28, &bpp, 2);
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++)
            {
                const uint8_t* s = rgba + (size_t)y * pitch + (size_t)x * 4;
                uint8_t* d = img + ((size_t)y * w + x) * 4;
                d[0] = s[2]; d[1] = s[1]; d[2] = s[0]; d[3] = s[3];
            }
        DWORD written = 0;
        WriteFile(f, hdr, 54, &written, NULL);
        WriteFile(f, img, (DWORD)size, &written, NULL);
        CloseHandle(f);
    }
    free(img);
}

static int g_step = -1;             /* -1 none being taken */
static char g_base[MAX_PATH];
void Pictures(const char* why)
{
    if (g_step >= 0) return;
    SYSTEMTIME t;
    GetLocalTime(&t);
    snprintf(g_base, sizeof g_base, "%ls\\%02d%02d%02d-%s", Dir(), t.wHour, t.wMinute, t.wSecond, why);
    g_step = 0;
    LOG("pictures: %s", g_base);
}

void PicturesFrame(uint32_t state, uint32_t presenter, bool calm, double now)
{
    if (g_cfg.pictures)
    {
        /* each place once, some seconds after it came up */
        enum { SHIP, TABLE, POD, MISSION, MENU, PLACES };
        static const char* kNames[PLACES] = {"ship", "war-table", "loadout", "mission", "game-menu"};
        static bool done[PLACES];
        static int place = -1;
        static double since;
        int here = !calm ? -1 : presenter == 1 ? MENU : state == HF_STATE_SHIP ? (presenter == 0 ? SHIP : presenter == 15 ? TABLE : presenter == 14 ? POD : -1)
            : state == HF_STATE_MISSION && !presenter ? MISSION : -1;
        if (here != place) { place = here; since = now; }
        if (place >= 0 && !done[place] && now - since > (place == MISSION ? 12 : place == MENU ? 2 : 5)) { done[place] = true; Pictures(kNames[place]); }
    }
    if (g_step < 0 || XrSnapshotPending()) return;
    char p[MAX_PATH + 16];
    if (g_step == 0) { snprintf(p, sizeof p, "%s-game.bmp", g_base); XrRequestSnapshot(p); }
    else if (g_step == 1 && EyesPicture()) { snprintf(p, sizeof p, "%s-second.bmp", g_base); XrRequestSnapshotOf(EyesPicture(), D3D12_RESOURCE_STATE_COPY_SOURCE, p); }
    else if (g_step == 2) HudLookNow();
    else if (g_step > 2) { g_step = -1; return; }
    g_step++;
}
