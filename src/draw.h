/* CPU drawing into RGBA images for the quad layers (the wrist pad, the stratagem keypad, the hologram). Pixels are
 * 0xAABBGGRR (R8G8B8A8). */
#pragma once
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

struct Canvas { uint32_t* px; int w, h; };
/* keys.cpp: a key drawn raised (its side below its top); lit: pushed in; hover: under the pointer's tip */
void DrawKeyCap(Canvas& c, int cx, int cy, int halfW, int halfH, bool lit, bool hover, uint32_t edge);

static inline uint32_t RGBA(int r, int g, int b, int a) { return ((uint32_t)a << 24) | ((uint32_t)b << 16) | ((uint32_t)g << 8) | (uint32_t)r; }
static inline uint32_t Mix(uint32_t a, uint32_t b, float t)
{
    if (t <= 0) return a;
    if (t >= 1) return b;
    uint32_t out = 0;
    for (int s = 0; s < 32; s += 8)
    {
        float x = (float)((a >> s) & 0xFF), y = (float)((b >> s) & 0xFF);
        out |= (uint32_t)(x + (y - x) * t + 0.5f) << s;
    }
    return out;
}

static inline void Put(Canvas& c, int x, int y, uint32_t v) { if (x >= 0 && y >= 0 && x < c.w && y < c.h) c.px[y * c.w + x] = v; }
/* v laid over the pixel, its alpha times cover / 255 (both straight alpha) */
static inline void Blend(Canvas& c, int x, int y, uint32_t v, uint32_t cover)
{
    if (x < 0 || y < 0 || x >= c.w || y >= c.h) return;
    uint32_t& d = c.px[y * c.w + x];
    uint32_t a = (v >> 24) * cover / 255, rest = (d >> 24) * (255 - a) / 255, sum = a + rest;
    if (!a) return;
    uint32_t out = sum << 24;
    for (int s = 0; s < 24; s += 8) out |= ((((v >> s) & 0xFF) * a + ((d >> s) & 0xFF) * rest + sum / 2) / sum) << s;
    d = out;
}
static inline void Clear(Canvas& c, uint32_t v) { for (int i = 0; i < c.w * c.h; i++) c.px[i] = v; }
static inline void Fill(Canvas& c, int x0, int y0, int x1, int y1, uint32_t v)
{
    for (int y = y0 < 0 ? 0 : y0; y < y1 && y < c.h; y++)
        for (int x = x0 < 0 ? 0 : x0; x < x1 && x < c.w; x++) c.px[y * c.w + x] = v;
}
/* a vertical gradient */
static inline void FillV(Canvas& c, int x0, int y0, int x1, int y1, uint32_t top, uint32_t bottom)
{
    for (int y = y0 < 0 ? 0 : y0; y < y1 && y < c.h; y++)
    {
        uint32_t v = Mix(top, bottom, (float)(y - y0) / (float)(y1 - y0 > 1 ? y1 - y0 - 1 : 1));
        for (int x = x0 < 0 ? 0 : x0; x < x1 && x < c.w; x++) c.px[y * c.w + x] = v;
    }
}
static inline void Frame(Canvas& c, int x0, int y0, int x1, int y1, int t, uint32_t v)
{
    Fill(c, x0, y0, x1, y0 + t, v); Fill(c, x0, y1 - t, x1, y1, v); Fill(c, x0, y0, x0 + t, y1, v); Fill(c, x1 - t, y0, x1, y1, v);
}
static inline void Disc(Canvas& c, float cx, float cy, float r, uint32_t v)
{
    for (int y = (int)floorf(cy - r - 1); y <= (int)ceilf(cy + r + 1); y++)
        for (int x = (int)floorf(cx - r - 1); x <= (int)ceilf(cx + r + 1); x++)
        {
            float in = r - sqrtf((x - cx) * (x - cx) + (y - cy) * (y - cy)) + 0.5f;
            if (in > 0) Blend(c, x, y, v, in >= 1 ? 255u : (uint32_t)(in * 255));
        }
}
/* A polygon (x, y of each corner), smooth: sixteen samples a pixel. */
static inline void Poly(Canvas& c, const float* p, int n, uint32_t v)
{
    float x0 = p[0], x1 = p[0], y0 = p[1], y1 = p[1];
    for (int i = 1; i < n; i++) { x0 = fminf(x0, p[2 * i]); x1 = fmaxf(x1, p[2 * i]); y0 = fminf(y0, p[2 * i + 1]); y1 = fmaxf(y1, p[2 * i + 1]); }
    for (int y = (int)floorf(y0); y <= (int)ceilf(y1); y++)
        for (int x = (int)floorf(x0); x <= (int)ceilf(x1); x++)
        {
            uint32_t hits = 0;
            for (int k = 0; k < 16; k++)
            {
                float sx = (float)x + ((float)(k & 3) - 1.5f) * 0.25f, sy = (float)y + ((float)(k >> 2) - 1.5f) * 0.25f;
                bool in = false;
                for (int i = 0, j = n - 1; i < n; j = i++)
                    if ((p[2 * i + 1] > sy) != (p[2 * j + 1] > sy) &&
                        sx < (p[2 * j] - p[2 * i]) * (sy - p[2 * i + 1]) / (p[2 * j + 1] - p[2 * i + 1]) + p[2 * i]) in = !in;
                hits += in;
            }
            if (hits) Blend(c, x, y, v, hits * 255 / 16);
        }
}
static inline void Triangle(Canvas& c, float ax, float ay, float bx, float by, float cx, float cy, uint32_t v)
{
    float p[6] = {ax, ay, bx, by, cx, cy};
    Poly(c, p, 3, v);
}
/* An arrow (dir 0 up, 1 right, 2 down, 3 left) centred at (x, y), s its half size: a head and a shaft. */
static inline void Arrow(Canvas& c, float x, float y, float s, int dir, uint32_t v)
{
    /* in the arrow's own frame: pointing up; rotated by dir quarter turns */
    float p[14] = {0, -1, 0.9f, -0.05f, 0.38f, -0.05f, 0.38f, 0.95f, -0.38f, 0.95f, -0.38f, -0.05f, -0.9f, -0.05f};
    for (int i = 0; i < 7; i++)
    {
        float px = p[2 * i], py = p[2 * i + 1];
        for (int k = 0; k < dir; k++) { float t = px; px = -py; py = t; }
        p[2 * i] = x + px * s;
        p[2 * i + 1] = y + py * s;
    }
    Poly(c, p, 7, v);
}

/* font.cpp: smooth capitals. scale: a capital 7 x scale pixels high (TextPx: cap pixels), its top at y. */
void Text(Canvas& c, int x, int y, const char* s, int scale, uint32_t v);
int TextWidth(const char* s, int scale);
void TextPx(Canvas& c, int x, int y, const char* s, int cap, uint32_t v);
int TextPxWidth(const char* s, int cap);

/* lab: an image as a 24-bit BMP, over a grey checkerboard (to see its alpha) */
static inline void SaveBmp(const wchar_t* path, const uint32_t* px, int w, int h)
{
    FILE* f = _wfopen(path, L"wb");
    if (!f) return;
    int row = (w * 3 + 3) & ~3;
    uint8_t hdr[54] = {'B', 'M'};
    uint32_t size = 54 + (uint32_t)(row * h), off = 54, info = 40;
    uint16_t planes = 1, bpp = 24;
    memcpy(hdr + 2, &size, 4); memcpy(hdr + 10, &off, 4); memcpy(hdr + 14, &info, 4);
    memcpy(hdr + 18, &w, 4); memcpy(hdr + 22, &h, 4); memcpy(hdr + 26, &planes, 2); memcpy(hdr + 28, &bpp, 2);
    fwrite(hdr, 1, 54, f);
    uint8_t* line = (uint8_t*)calloc((size_t)row, 1);
    for (int y = h - 1; y >= 0 && line; y--)
    {
        for (int x = 0; x < w; x++)
        {
            uint32_t p = px[y * w + x];
            float a = (float)(p >> 24) / 255.0f;
            int bg = ((x / 16 + y / 16) & 1) ? 70 : 50;
            line[x * 3 + 0] = (uint8_t)(bg + ((int)((p >> 16) & 0xFF) - bg) * a);
            line[x * 3 + 1] = (uint8_t)(bg + ((int)((p >> 8) & 0xFF) - bg) * a);
            line[x * 3 + 2] = (uint8_t)(bg + ((int)(p & 0xFF) - bg) * a);
        }
        fwrite(line, 1, (size_t)row, f);
    }
    free(line);
    fclose(f);
}
