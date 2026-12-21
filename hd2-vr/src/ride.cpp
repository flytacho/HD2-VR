/* What the Helldiver sits in or stands at: a gun that stands by itself, a mech, a car.
 *
 * Guns and mechs: their gun counts as the weapon in the Helldiver's hand - but it is not in it: its model stands apart from
 * the hand, where a held one's origin is exactly there. The eye goes over the gunner's head then (over the gun, out of the
 * mech's roof: from the seat the lab saw the gun's back, and the mech's shut canopy), the arms stay on the grips as the game
 * has them, and the shots leave the gun's own barrels. The controller still says where it aims.
 *
 * Cars: nothing in the game's state that the mod reads says "in a seat", but the Helldiver's root is inside the car then, at
 * a place that moves with it. From the seat the game draws a whole cabin. You face the car's front as you get in, your head
 * sits where the Helldiver's does, and the cabin stays still around you as the car turns. At the wheel: the right trigger
 * gives gas, the left brakes and goes back, the left stick steers - or a hand that takes the wheel (its grip held).
 *
 * Seen from behind, as it is unless VR SETTINGS says from the seat: cars, the gun on one and mechs. In the seat the vehicle's own
 * body takes most of the view (a headset test: "the vehicle blocks the view"). The eye stands over and behind the vehicle,
 * level whatever it drives over; it comes round with a car's heading and stays yours to turn behind a mech. */
#include "common.h"

Ride g_ride;

static V3 ToRide(V3 world) { V3 d = world - g_ride.at; return {Dot(d, g_ride.rot.r[0]), Dot(d, g_ride.rot.r[1]), Dot(d, g_ride.rot.r[2])}; }
static V3 FromRide(V3 local) { return g_ride.at + VxM(local, g_ride.rot); }

/* the vehicle as it stands now; false: gone */
static bool Pose()
{
    float w[16];
    uint32_t u = g_ride.unit;
    if (!u || (g_eng.alive && !(g_eng.alive(u) & 0xFF)) || !g_eng.unitFromHandle(u)) return false;
    const float* m = g_eng.worldPose(u, 0);
    if (!m || g_hf->read((uintptr_t)m, w, sizeof w)) return false;
    g_ride.at = {w[12], w[13], w[14]};
    g_ride.rot = MNormRows({{{w[0], w[1], w[2]}, {w[4], w[5], w[6]}, {w[8], w[9], w[10]}}});
    return true;
}

void RideSee(bool mission, V3 root, const M3& body, V3 headBone, double now)
{
    static int seen;
    static double since;
    GunPoints gun;
    V3 hand;
    Ride by;
    WeaponsGunPoints(&gun);
    /* A gun that was in the hand once is one for the hand, wherever it is this moment: changed, drawn, thrown past or reloaded its
     * model is up to a metre off for a third of a second, and the eye went up as at a mounted one (two headset sessions, 30 times). */
    static uint64_t own[128];
    static int owns;
    bool mine = false, apart = mission && gun.haveRoot && BodyAttachWorld(1, &hand, NULL);
    for (int i = 0; i < owns && apart && !mine; i++) mine = own[i] == g_heldResource;
    if (apart && !mine && Len(gun.root - hand) < 0.1f && owns < 128) { own[owns++] = g_heldResource; mine = true; }
    apart = apart && !mine && Len(gun.root - hand) > 0.3f;
    bool empty = mission && g_selection == 0 && !g_heldEntity;
    bool vehicle = mission && WeaponsVehicleAt(root, 3.2f, &by);
    V3 d = root - by.at, in = {Dot(d, by.rot.r[0]), Dot(d, by.rot.r[1]), Dot(d, by.rot.r[2])};
    float flat = sqrtf(d.x * d.x + d.y * d.y), over = headBone.z - by.at.z;
    /* in a seat the body is inside the car, points where it does and leans as it does: no one on foot, on its roof or between a
     * mech's legs is all of that. A mech's pilot is over its middle; a vehicle's gunner is not: behind it on a car, at the sides on
     * a mission's big rig (taken for a mech in 0.29: the triggers were the wrong way around there). */
    bool seat = vehicle && !by.mech && fabsf(in.x) < 0.95f && fabsf(in.y) < 2.2f && in.z > 0.35f && in.z < 1.3f &&
        ((g_ride.unit == by.unit && g_ride.what != RIDE_MECH) || (Dot(body.r[1], by.rot.r[1]) > 0.995f && Dot(body.r[2], by.rot.r[2]) > 0.999f));
    bool beside = vehicle && flat < 2.2f, pilot = beside && fabsf(in.x) < 0.6f && fabsf(in.y) < 0.65f && over > 2.2f;
    bool carGun = apart && vehicle && !by.mech && in.z > 0.35f && in.z < 5 && Dot(body.r[2], by.rot.r[2]) > 0.99f;
    int what = carGun ? RIDE_GUN : pilot && (apart || empty) ? RIDE_MECH : apart ? RIDE_GUN : seat || (beside && empty && !by.mech) ? RIDE_CAR : RIDE_NONE;
    bool wheel = what == RIDE_CAR && in.x < 0 && in.y > 0.2f; /* (the seat behind it: -0.2) */
    if (beside && !g_heldEntity) g_ride.boardedAt = now;
    if (what != seen) { seen = what; since = now; }
    if (what == g_ride.what) g_ride.driver = wheel;
    if (what == g_ride.what || now - since < (empty ? 1.0 : apart && what == RIDE_GUN ? 0.5 : 0.25)) return; /* (a new gun's first moment, too) */
    by.boardedAt = g_ride.boardedAt;
    g_ride = by;
    g_ride.what = what;
    g_ride.in = in;
    if (!what || (what == RIDE_GUN && !carGun)) g_ride.unit = 0; /* (on foot; a gun that stands on the ground) */
    g_ride.driver = wheel;
    const char* kNames[] = {"on foot", carGun ? "at a vehicle's gun" : "at a gun that stands by itself", "in a mech", "in a car"};
    static int logs;
    if (logs++ < 60)
        LOG("ride: %s%s (selection %u, held %016llx, its model %.2f m from the hand; a vehicle %s (%016llx), you at %.2f %.2f %.2f in it, the head %.2f m over it)%s",
            kNames[what], g_ride.driver ? ", at the wheel" : "", g_selection, (unsigned long long)g_heldResource, apart ? (double)Len(gun.root - hand) : 0.0,
            vehicle ? "here" : "not near", vehicle ? (unsigned long long)by.kind : 0ull, (double)in.x, (double)in.y, (double)in.z, vehicle ? (double)over : 0.0,
            RideSeatPad() ? ": the triggers also go to the game's pad (a tall vehicle's seat: its wheel or its gun)" : "");
}

/* A seat high in a big vehicle - the GATER drill truck of the mobile E-711 extraction (its seat 3.5 m over its middle; the
 * user: "I couldn't move the truck") - holds a gun, so it was taken for a gun's seat: the triggers fired (the mouse) and
 * the game's pad, whose right trigger is the gas on a vehicle, got none. There the triggers go to the pad too: at the wheel
 * the right one drives and the left brakes, at a gun the pad's right trigger fires as the mouse does. */
bool RideSeatPad() { return g_ride.what == RIDE_GUN && g_ride.unit && !g_ride.mech && g_ride.in.z > 2.0f; }

/* in a car or at its gun: what you see goes with it */
static bool InCar() { return g_ride.unit && (g_ride.what == RIDE_CAR || g_ride.what == RIDE_GUN); }
bool RideBehind() { return g_ride.unit && g_ride.what && !g_cfg.vehicleSeat; }

/* The eye behind the vehicle. ahead: the way you face (world, level). Its height follows the ground slowly, and what is behind a car
 * on a slope is as much higher or lower. */
/* The game keeps its own camera in front of walls and hills. As much nearer to the vehicle as it stands than it has stood with
 * nothing in the way, as much nearer the eye. */
static float g_room = 1;
void RideGameCamera(V3 camera)
{
    static uint32_t unit;
    static float most;
    static double since;
    if (!RideBehind()) { unit = 0; g_room = 1; return; }
    double now = NowSeconds();
    float d = Len(camera - g_ride.at - V3{0, 0, g_ride.what == RIDE_MECH ? 3.0f : 1.2f});
    if (unit != g_ride.unit) { unit = g_ride.unit; most = 0; since = now; }
    if (now - since < 1 || d > 20) return; /* (it is still on its way there) */
    most = fmaxf(most, d);
    float want = Clampf(d / (most * 0.65f), 0.25f, 1); /* (it stands further back at speed) */
    g_room += (want - g_room) * (want < g_room ? 0.25f : 0.03f);
    static double nextLab;
    if (LabActive() && now > nextLab) { nextLab = now + 1; LOG("lab: the game's camera %.1f m from the vehicle (most %.1f): room %.2f", (double)d, (double)most, (double)g_room); }
}
bool RideEyeBehind(V3 ahead, V3* eye)
{
    static uint32_t unit;
    static double before;
    static float z, slope;
    if (!RideBehind() || !Pose()) { unit = 0; return false; }
    double now = NowSeconds();
    float k = 1 - expf(-(float)fmin(now - before, 0.1) / 0.2f), up = g_ride.what == RIDE_MECH ? 4.6f : 2.9f, back = g_ride.what == RIDE_MECH ? 6.5f : 6.0f;
    float tilt = g_ride.what == RIDE_MECH ? 0 : Dot(ahead, {g_ride.rot.r[1].x, g_ride.rot.r[1].y, 0}) * g_ride.rot.r[1].z;
    before = now;
    if (unit != g_ride.unit) { z = g_ride.at.z; slope = tilt; }
    unit = g_ride.unit;
    z = Clampf(z + (g_ride.at.z - z) * k, g_ride.at.z - 1, g_ride.at.z + 1);
    slope += (tilt - slope) * k * 0.6f;
    back *= g_room;
    float low = g_ride.what == RIDE_MECH ? 3.6f : 1.9f; /* (near: just over the roof) */
    *eye = V3{g_ride.at.x, g_ride.at.y, z + low + (up - low) * g_room - slope * back} - ahead * back;
    return true;
}

/* How far the car has turned since the last call (radians); *boarded: just got in, its heading instead. */
float RideTurned(bool* boarded)
{
    static uint32_t unit;
    static float last, rest;
    static double before;
    double now = NowSeconds();
    float dt = (float)fmin(now - before, 0.1);
    before = now;
    *boarded = false;
    if (!InCar() || !Pose()) { unit = 0; return 0; }
    float yaw = atan2f(g_ride.rot.r[1].y, g_ride.rot.r[1].x), d = WrapRad(yaw - last);
    last = yaw;
    if (unit == g_ride.unit)
    {
        if (!RideBehind()) return d;
        /* from behind the view comes round a little after the car, and its shaking over stones does not reach you */
        rest = WrapRad(rest + d);
        d = rest * (1 - expf(-dt / 0.25f));
        rest -= d;
        return d;
    }
    unit = g_ride.unit;
    rest = 0;
    *boarded = g_ride.what == RIDE_CAR; /* (a gunner looks where the gun does) */
    return *boarded ? yaw : 0;
}

/* The eye in a car: where the head is in it, without the body's swaying. */
bool RideEye(V3 headBone, V3* eye)
{
    static V3 seat;
    static uint32_t unit;
    if (!InCar() || !Pose()) { unit = 0; return false; }
    V3 h = ToRide(headBone);
    if (unit != g_ride.unit || Len(h - seat) > 0.6f) seat = h;
    unit = g_ride.unit;
    seat = Lerp(seat, h, 0.04f);
    *eye = FromRide(seat) + V3{0, 0, g_ride.what == RIDE_GUN ? 0.15f : g_cfg.carUp};
    return true;
}

/* A place found before the scene's update (the eye), where the car has taken it by now: at 50 km/h a frame is 30 cm, and the
 * cabin slid that far ahead of the eye. */
V3 RideCarry(V3 world)
{
    if (RideBehind()) { V3 was = g_ride.at; return Pose() ? world + V3{g_ride.at.x - was.x, g_ride.at.y - was.y, 0} : world; }
    if (!InCar()) return world;
    V3 local = ToRide(world);
    return Pose() ? FromRide(local) : world;
}

/* ---- at the wheel ----
 * A hand takes the wheel where it is as its grip closes: the wheel's middle is then 17 cm inward of it, whatever the drawn
 * one's place, and turning that hand around it turns the wheel (80 degrees: all the way). Two hands: what both do. */
static struct { bool on; V3 middle; float angle; } g_wheel[2];
bool RideOnWheel(int hand) { return g_ride.what == RIDE_CAR && g_ride.driver && g_wheel[hand].on; }

Drive RideDrive(const InputState& in, V3 right, double now)
{
    static double before;
    static float steer;
    float dt = Clampf((float)(now - before), 0, 0.1f), turned = 0;
    int holding = 0;
    before = now;
    Drive out;
    for (int h = 0; h < 2; h++)
    {
        const HandState& s = in.hand[h];
        auto& w = g_wheel[h];
        V3 at = ToV(s.grip.position);
        bool hold = s.valid && s.squeeze > (w.on ? 0.35f : 0.6f);
        bool onRight = ArmOf(h) == 1;
        if (hold && !w.on) { w.middle = at + right * (onRight ? -0.17f : 0.17f); w.angle = onRight ? 0 : 3.14159265f; XrHaptic(h, 0.5f, 0.04f); }
        w.on = hold;
        if (!hold) continue;
        holding++;
        V3 d = at - w.middle;
        float x = Dot(d, right), a = atan2f(d.y, x);
        if (sqrtf(x * x + d.y * d.y) < 0.05f) continue; /* (over the middle: no angle) */
        turned += WrapRad(a - w.angle);
        w.angle = a;
    }
    const XrVector2f& stick = in.hand[0].stick;
    if (holding) steer = Clampf(steer - turned / (float)holding / (80 * kDeg), -1, 1);
    else
    {
        float want = fabsf(stick.x) > 0.15f ? (stick.x - (stick.x > 0 ? 0.15f : -0.15f)) / 0.85f : 0, step = 5 * dt;
        steer += Clampf(want - steer, -step, step);
    }
    out.steer = steer;
    out.gas = fmaxf(in.hand[1].trigger, holding ? 0 : stick.y);
    out.brake = fmaxf(in.hand[0].trigger, holding ? 0 : -stick.y);
    return out;
}
