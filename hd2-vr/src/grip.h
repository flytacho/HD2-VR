/* How a weapon lies in the hand (0.38): the arithmetic only, so it is checked against every weapon's model without the game.
 *
 * A weapon's model has the right hand at its origin. A gun lies ahead of it (+Y in the model, its top +Z): its frame is the
 * controller's pointing ray. A melee weapon stands up from it (+Z, its edge to +Y: measured on all nine models the game's files have,
 * 0.6 to 1.4 m long): laid along the ray like a gun it stood square to it, where a thing held in a fist leans about 60 degrees up
 * from a Touch controller's ray (testers, of the melee weapons of warbonds: "off angle"). So its frame is the controller's own
 * handle: the weapon goes where the stick in your hand would. */
#pragma once
#include "vrmath.h"

/* The handle's lean over the pointing ray, radians: 0 along it, 90 degrees square to it. The runtime's grip pose has the handle along
 * -Z, from the little finger to the thumb (OpenXR). One that says something else (a stand-in's: both the same): a Touch's 60. */
static inline float HandleLean(Q grip, Q aim)
{
    V3 handle = QRot(QConj(aim), QRot(grip, {0, 0, -1}));
    float lean = atan2f(handle.y, -handle.z);
    return lean > 25 * kDeg && lean < 100 * kDeg ? lean : 60 * kDeg;
}
/* The weapon's frame (-Z ahead, +Y up, as the ray's). tilt, degrees: a gun's muzzle up, a melee weapon's head forward. */
static inline Q WeaponFrame(Q grip, Q aim, bool melee, float tilt)
{
    float pitch = melee ? HandleLean(grip, aim) - (90 + tilt) * kDeg : tilt * kDeg;
    return QMul(aim, QAxisAngle({1, 0, 0}, pitch));
}

/* Both hands on it: where the left one counts as being, in the weapon's frame (right, ahead, up). The weapon's own place for it when
 * the hand is there: the weapon then lies between your hands as it lies between the Helldiver's. Where it is, when it is elsewhere:
 * up to 0.37.1 the weapon swung round to bring its own place onto the line of the hands - 45 degrees on the launchers (that place is
 * beside the tube), 40 on short guns (it is 13 cm from the other hand, nearer than two controllers come). */
static inline V3 LeftHandAt(bool known, V3 own, V3 hand)
{
    return known && Len(own) > 0.18f && Dot(Norm(own), Norm(hand)) > cosf(15 * kDeg) ? own : hand;
}
/* that frame turned so the left hand's place lies on the line of the hands (line: from the right to the left, the frame's space) */
static inline Q TwoHandTurn(V3 right, V3 fwd, V3 up, V3 at, V3 line)
{
    if (Len(line) <= 0.12f || Len(at) <= 0.12f) return QIdentity(); /* (a pistol's other hand: no line to speak of) */
    return QFromTo(Norm(right * at.x + fwd * at.y + up * at.z), Norm(line));
}

/* A swing of a melee weapon: its head (half a metre up it) and the hand, metres a second, and which way the head goes - forwards, down
 * or across, not up or back (that is the swing being drawn). scale: melee_swing_speed, a fist's. */
static inline bool MeleeSwing(V3 head, V3 hand, V3 ahead, float scale)
{
    float speed = Len(head);
    if (speed < 1.6f * scale || Len(hand) < 0.4f * scale) return false;
    V3 d = head * (1 / speed);
    float forwards = Dot(d, ahead);
    return d.y < 0.5f && (forwards > 0.3f || d.y < -0.5f || (forwards > -0.2f && fabsf(Dot(d, Cross(ahead, {0, 1, 0}))) > 0.6f));
}
