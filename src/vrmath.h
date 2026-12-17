/* Small vector, quaternion and 3x3 matrix helpers.
 *
 * Conventions:
 *   OpenXR ("local" space): right-handed, +Y up, -Z forward, +X right.
 *   Game world: right-handed, +Z up. A pose's rotation is three ROWS: right, forward, up (row-vector convention:
 *   world = local * M). The camera and the bones use it.
 *   XrToWorld(): the fixed change of basis OpenXR -> game (forward -Z -> +X, right +X -> -Y, up +Y -> +Z), then a yaw. */
#pragma once
#include <math.h>

static const float kPi = 3.14159265358979f;
static const float kDeg = kPi / 180.0f;

struct V3 { float x, y, z; };
static inline V3 operator+(V3 a, V3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
static inline V3 operator-(V3 a, V3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
static inline V3 operator-(V3 a) { return {-a.x, -a.y, -a.z}; }
static inline V3 operator*(V3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
static inline V3 operator*(float s, V3 a) { return {a.x * s, a.y * s, a.z * s}; }
static inline float Dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static inline V3 Cross(V3 a, V3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
static inline float Len(V3 a) { return sqrtf(Dot(a, a)); }
static inline V3 Norm(V3 a, V3 fallback = {0, 0, 1})
{
    float l = Len(a);
    return l > 1e-6f ? a * (1.0f / l) : fallback;
}
static inline V3 Lerp(V3 a, V3 b, float t) { return a + (b - a) * t; }
static inline float Clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }
static inline float WrapRad(float a)
{
    while (a > kPi) a -= 2 * kPi;
    while (a < -kPi) a += 2 * kPi;
    return a;
}

/* Quaternion (x, y, z, w), Hamilton product, rotates column vectors: v' = q v q*. */
struct Q { float x, y, z, w; };
static inline Q QIdentity() { return {0, 0, 0, 1}; }
static inline Q QMul(Q a, Q b)
{
    return {a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
            a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
            a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
            a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
}
static inline Q QConj(Q q) { return {-q.x, -q.y, -q.z, q.w}; }
static inline Q QNorm(Q q)
{
    float l = sqrtf(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    return l > 1e-8f ? Q{q.x / l, q.y / l, q.z / l, q.w / l} : QIdentity();
}
static inline V3 QRot(Q q, V3 v)
{
    V3 u = {q.x, q.y, q.z};
    V3 t = Cross(u, v) * 2.0f;
    return v + t * q.w + Cross(u, t);
}
static inline Q QAxisAngle(V3 axis, float angle)
{
    V3 a = Norm(axis);
    float s = sinf(angle * 0.5f);
    return {a.x * s, a.y * s, a.z * s, cosf(angle * 0.5f)};
}
/* The shortest rotation taking unit vector a onto unit vector b. */
static inline Q QFromTo(V3 a, V3 b)
{
    float d = Dot(a, b);
    if (d > 0.999999f) return QIdentity();
    if (d < -0.999999f)
    {
        V3 axis = Cross({1, 0, 0}, a);
        if (Len(axis) < 1e-3f) axis = Cross({0, 1, 0}, a);
        return QAxisAngle(axis, kPi);
    }
    V3 c = Cross(a, b);
    return QNorm({c.x, c.y, c.z, 1.0f + d});
}

/* How far a picture reaches from straight ahead: the tangents to its left, right, lower and upper edge, each counted
 * outwards (a symmetric picture: l == r, b == t). */
struct Span { float l = 1, r = 1, b = 1, t = 1; };
static inline Span SpanOf(float verticalFov, float aspect) { float t = tanf(verticalFov * 0.5f); return {t * aspect, t * aspect, t, t}; }

/* 3x3 rotation as rows (right, forward, up in the game's convention). */
struct M3 { V3 r[3]; };
static inline V3 VxM(V3 v, const M3& m) { return m.r[0] * v.x + m.r[1] * v.y + m.r[2] * v.z; }
static inline M3 MMul(const M3& a, const M3& b) { return {{VxM(a.r[0], b), VxM(a.r[1], b), VxM(a.r[2], b)}}; }
static inline M3 MT(const M3& a)
{
    return {{{a.r[0].x, a.r[1].x, a.r[2].x}, {a.r[0].y, a.r[1].y, a.r[2].y}, {a.r[0].z, a.r[1].z, a.r[2].z}}};
}
static inline M3 MRotRows(Q q, const M3& m) { return {{QRot(q, m.r[0]), QRot(q, m.r[1]), QRot(q, m.r[2])}}; }
static inline M3 MNormRows(const M3& m) { return {{Norm(m.r[0]), Norm(m.r[1]), Norm(m.r[2])}}; }

/* Quaternion from an orthonormal basis given as COLUMN axes (x, y, z) of the rotated frame. */
static inline Q QFromAxes(V3 x, V3 y, V3 z)
{
    float m00 = x.x, m01 = y.x, m02 = z.x, m10 = x.y, m11 = y.y, m12 = z.y, m20 = x.z, m21 = y.z, m22 = z.z;
    float t = m00 + m11 + m22;
    Q q;
    if (t > 0) { float s = sqrtf(t + 1.0f) * 2; q = {(m21 - m12) / s, (m02 - m20) / s, (m10 - m01) / s, 0.25f * s}; }
    else if (m00 > m11 && m00 > m22) { float s = sqrtf(1.0f + m00 - m11 - m22) * 2; q = {0.25f * s, (m01 + m10) / s, (m02 + m20) / s, (m21 - m12) / s}; }
    else if (m11 > m22) { float s = sqrtf(1.0f + m11 - m00 - m22) * 2; q = {(m01 + m10) / s, 0.25f * s, (m12 + m21) / s, (m02 - m20) / s}; }
    else { float s = sqrtf(1.0f + m22 - m00 - m11) * 2; q = {(m02 + m20) / s, (m12 + m21) / s, 0.25f * s, (m10 - m01) / s}; }
    return QNorm(q);
}

/* MurmurHash64A (seed 0), the engine's IdString64; IdString32 is its high 32 bits. */
static inline uint64_t Murmur64(const void* key, int len)
{
    const uint64_t m = 0xc6a4a7935bd1e995ull;
    const int r = 47;
    uint64_t h = (uint64_t)len * m;
    const unsigned char* data = (const unsigned char*)key;
    int blocks = len / 8;
    for (int i = 0; i < blocks; i++)
    {
        uint64_t k;
        memcpy(&k, data + i * 8, 8);
        k *= m; k ^= k >> r; k *= m;
        h ^= k; h *= m;
    }
    const unsigned char* tail = data + blocks * 8;
    switch (len & 7)
    {
    case 7: h ^= (uint64_t)tail[6] << 48; [[fallthrough]];
    case 6: h ^= (uint64_t)tail[5] << 40; [[fallthrough]];
    case 5: h ^= (uint64_t)tail[4] << 32; [[fallthrough]];
    case 4: h ^= (uint64_t)tail[3] << 24; [[fallthrough]];
    case 3: h ^= (uint64_t)tail[2] << 16; [[fallthrough]];
    case 2: h ^= (uint64_t)tail[1] << 8; [[fallthrough]];
    case 1: h ^= (uint64_t)tail[0]; h *= m;
    }
    h ^= h >> r; h *= m; h ^= h >> r;
    return h;
}
static inline uint32_t IdString32(const char* s) { return (uint32_t)(Murmur64(s, (int)strlen(s)) >> 32); }
