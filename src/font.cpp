/* The lettering of the mod's own pictures (the arm pad, the keys, the codes, the ammunition on the gun, the notices):
 * Windows' Bahnschrift, the road-sign face nearest to the game's own, in capitals, smooth. Each letter is drawn once a size
 * by GDI and kept; then it is only blended. Up to 0.26 these were 5 x 7 blocks. */
#include "common.h"
#include "draw.h"

struct Letter { uint8_t* cover; int w, h, left, advance; }; /* cover: 0..255 a pixel, the line's full height; left: its first column from the pen */
struct Face { int cap; int top; Letter letters[96]; };       /* cap: a capital's height in pixels; top: the row it starts at */
static Face g_faces[12];
static int g_faceCount;

/* (HellForge links a mod with the C library and the few Windows libraries every mod has: GDI is not one of them) */
#define GDI_ALL(X) X(CreateCompatibleDC) X(CreateFontW) X(SelectObject) X(GetTextFaceW) X(DeleteObject) X(CreateDIBSection) X(SetBkMode) X(SetTextColor)     X(GetTextMetricsW) X(TextOutW) X(GdiFlush) X(GetTextExtentPoint32W) X(DeleteDC)
#define X(name) static decltype(&::name) p##name;
GDI_ALL(X)
#undef X
static bool LoadGdi()
{
    static int state;
    if (state) return state > 0;
    HMODULE m = LoadLibraryExW(L"gdi32.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    bool ok = m != NULL;
#define X(name) if (m) p##name = (decltype(&::name))(void*)GetProcAddress(m, #name); ok = ok && p##name;
    GDI_ALL(X)
#undef X
    state = ok ? 1 : -1;
    return ok;
}

static HFONT MakeFont(int em, const wchar_t* name)
{
    return pCreateFontW(-em, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
        DEFAULT_PITCH | FF_SWISS, name);
}

static bool DrawFace(Face& f, int cap)
{
    f = {};
    f.cap = cap;
    if (!LoadGdi()) return false;
    HDC dc = pCreateCompatibleDC(NULL);
    if (!dc) return false;
    int em = (int)lroundf((float)cap * 1.42f), side = em * 2 + 8;
    static const wchar_t* kNames[] = {L"Bahnschrift SemiCondensed", L"Bahnschrift", L"Segoe UI Semibold", L"Arial"};
    HFONT font = NULL;
    HGDIOBJ oldFont = NULL;
    for (auto name : kNames)
    {
        font = MakeFont(em, name);
        if (!font) continue;
        HGDIOBJ was = pSelectObject(dc, font);
        if (!oldFont) oldFont = was;
        wchar_t got[LF_FACESIZE] = L"";
        pGetTextFaceW(dc, LF_FACESIZE, got);
        if (!_wcsicmp(got, name) || name == kNames[3]) break;
        pSelectObject(dc, oldFont);
        pDeleteObject(font);
        font = NULL;
    }
    BITMAPINFO bi = {};
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = side;
    bi.bmiHeader.biHeight = -side;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    uint32_t* bits = NULL;
    HBITMAP dib = pCreateDIBSection(dc, &bi, DIB_RGB_COLORS, (void**)&bits, NULL, 0);
    bool ok = font && dib && bits;
    if (ok)
    {
        HGDIOBJ oldMap = pSelectObject(dc, dib);
        pSetBkMode(dc, TRANSPARENT);
        pSetTextColor(dc, RGB(255, 255, 255));
        TEXTMETRICW tm = {};
        pGetTextMetricsW(dc, &tm);
        f.top = (int)tm.tmAscent - cap;
        int pen = em / 2;
        for (int i = 1; i < 96; i++) /* ('!' .. '~'; a space is only its advance) */
        {
            wchar_t ch = (wchar_t)(32 + i);
            memset(bits, 0, (size_t)side * side * 4);
            pTextOutW(dc, pen, 0, &ch, 1);
            pGdiFlush();
            int x0 = side, x1 = -1;
            for (int y = 0; y < side; y++)
                for (int x = 0; x < side; x++)
                    if ((bits[y * side + x] >> 8) & 0xFF) { if (x < x0) x0 = x; if (x > x1) x1 = x; }
            SIZE size = {};
            pGetTextExtentPoint32W(dc, &ch, 1, &size);
            Letter& l = f.letters[i];
            l.advance = size.cx;
            if (x1 < x0) continue;
            l.w = x1 - x0 + 1;
            l.h = (int)tm.tmHeight < side ? (int)tm.tmHeight : side;
            l.left = x0 - pen;
            l.cover = (uint8_t*)malloc((size_t)l.w * l.h);
            for (int y = 0; l.cover && y < l.h; y++)
                for (int x = 0; x < l.w; x++) l.cover[y * l.w + x] = (uint8_t)((bits[y * side + x0 + x] >> 8) & 0xFF);
        }
        wchar_t space = L' ';
        SIZE size = {};
        pGetTextExtentPoint32W(dc, &space, 1, &size);
        f.letters[0].advance = size.cx;
        pSelectObject(dc, oldMap);
    }
    if (oldFont) pSelectObject(dc, oldFont);
    if (font) pDeleteObject(font);
    if (dib) pDeleteObject(dib);
    pDeleteDC(dc);
    return ok;
}

static const Face* FaceOf(int cap)
{
    for (int i = 0; i < g_faceCount; i++) if (g_faces[i].cap == cap) return &g_faces[i];
    if (g_faceCount >= (int)(sizeof g_faces / sizeof *g_faces)) return &g_faces[0];
    Face& f = g_faces[g_faceCount];
    if (!DrawFace(f, cap))
    {
        static bool told;
        if (!told) { told = true; LOG("font: no letters could be drawn"); }
        f.cap = cap;
    }
    g_faceCount++;
    return &f;
}
static int IndexOf(char ch)
{
    if (ch >= 'a' && ch <= 'z') ch = (char)(ch - 32);
    return ch >= 32 && ch < 127 ? ch - 32 : 0;
}

int TextPxWidth(const char* s, int cap)
{
    const Face* f = FaceOf(cap);
    int w = 0;
    for (; *s; s++) w += f->letters[IndexOf(*s)].advance;
    return w;
}
void TextPx(Canvas& c, int x, int y, const char* s, int cap, uint32_t v)
{
    const Face* f = FaceOf(cap);
    for (; *s; s++)
    {
        const Letter& l = f->letters[IndexOf(*s)];
        if (l.cover)
            for (int r = 0; r < l.h; r++)
                for (int k = 0; k < l.w; k++)
                    if (uint32_t cover = l.cover[r * l.w + k]) Blend(c, x + l.left + k, y - f->top + r, v, cover);
        x += l.advance;
    }
}
int TextWidth(const char* s, int scale) { return TextPxWidth(s, 7 * scale); }
void Text(Canvas& c, int x, int y, const char* s, int scale, uint32_t v) { TextPx(c, x, y, s, 7 * scale, v); }
