// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#include "motionrig.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <cstdint>
#include <numbers>
#include <limits>
#include <optional>

namespace AE::MotionRig {
namespace {
constexpr float epsilon = 1.0e-6F;
// Matrix decomposition during animation export can introduce a few ppm of
// axis drift even when the authored joint scale is uniform.
constexpr float uniformScaleTolerance = 1.0e-5F;
struct V {
    float x{}, y{}, z{};
};
struct Q {
    float x{}, y{}, z{}, w{1};
};
V operator+(V a, V b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
V operator-(V a, V b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
V operator*(V a, float s) { return {a.x * s, a.y * s, a.z * s}; }
float Dot(V a, V b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
V Cross(V a, V b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
float Length(V a) { return std::sqrt(Dot(a, a)); }
V Unit(V a) {
    const float n = Length(a);
    return n > epsilon ? a * (1 / n) : V{};
}
V ReadV(const float *a) { return {a[0], a[1], a[2]}; }
Q ReadQ(const float *a) { return {a[0], a[1], a[2], a[3]}; }
float Dot(Q a, Q b) { return a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w; }
Q Normalize(Q a) {
    const float s = 1 / std::sqrt(Dot(a, a));
    return {a.x * s, a.y * s, a.z * s, a.w * s};
}
Q Inverse(Q a) { return {-a.x, -a.y, -a.z, a.w}; }
Q Mul(Q a, Q b) {
    return {a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y, a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
            a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w, a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
}
V Rotate(Q q, V v) {
    const V t = Cross({q.x, q.y, q.z}, v) * 2;
    return v + t * q.w + Cross({q.x, q.y, q.z}, t);
}
V Perpendicular(V v) {
    const V axis = std::abs(v.x) < 0.7F ? V{1, 0, 0} : V{0, 1, 0};
    return Unit(Cross(v, axis));
}
Q Between(V a, V b) {
    a = Unit(a);
    b = Unit(b);
    const float d = std::clamp(Dot(a, b), -1.0F, 1.0F);
    if (d < -0.999999F) {
        const V axis = Perpendicular(a);
        return {axis.x, axis.y, axis.z, 0};
    }
    const V c = Cross(a, b);
    return Normalize({c.x, c.y, c.z, 1 + d});
}
Q Blend(Q a, Q b, float t) {
    float d = Dot(a, b);
    if (d < 0) {
        b = {-b.x, -b.y, -b.z, -b.w};
        d = -d;
    }
    float x = 1 - t, y = t;
    if (d < 0.9995F) {
        const float angle = std::acos(std::clamp(d, 0.0F, 1.0F));
        x = std::sin((1 - t) * angle) / std::sin(angle);
        y = std::sin(t * angle) / std::sin(angle);
    }
    return Normalize({a.x * x + b.x * y, a.y * x + b.y * y, a.z * x + b.z * y, a.w * x + b.w * y});
}
void Write(float *out, Q q) {
    out[0] = q.x;
    out[1] = q.y;
    out[2] = q.z;
    out[3] = q.w;
}
bool Finite(const float *a, int count) {
    for (int i = 0; i < count; ++i)
        if (!std::isfinite(a[i]))
            return false;
    return true;
}
// Intersect the forward head ray with the shoulder-centered reach shell. Clamp the
// preferred distance along the ray, not radially from the shoulder (which would leave the ray).
std::optional<float> ReachableAimDistance(V fromShoulder, V unitRay, float preferred, float minimum, float maximum) {
    const float center = -Dot(fromShoulder, unitRay);
    const V perpendicular = fromShoulder + unitRay * center;
    const float missSquared = Dot(perpendicular, perpendicular);
    const float outerSquared = maximum * maximum - missSquared;
    if (outerSquared < 0.0F)
        return std::nullopt;
    const float outer = std::sqrt(outerSquared);
    const float low = std::max(0.0F, center - outer), high = center + outer;
    if (high < low)
        return std::nullopt;
    const float distance = std::clamp(preferred, low, high);
    const float innerSquared = minimum * minimum - missSquared;
    if (innerSquared <= 0.0F)
        return distance;
    const float inner = std::sqrt(innerSquared);
    const float before = center - inner, after = center + inner;
    if (distance <= before || distance >= after)
        return distance;
    if (before >= low && (after > high || distance - before <= after - distance))
        return before;
    return after <= high ? std::optional<float>{after} : std::nullopt;
}

struct Sphere {
    V center;
    float radius = 0.0F;
};
struct BendCircle {
    V center, bend, side, tip;
    float radius;
    V At(float angle) const { return center + (bend * std::cos(angle) + side * std::sin(angle)) * radius; }
};
float SquaredDistanceToSegment(V at, V from, V to) {
    const V segment = to - from;
    const float size = Dot(segment, segment);
    const float t = size > epsilon * epsilon ? std::clamp(Dot(at - from, segment) / size, 0.0F, 1.0F) : 0.0F;
    const V offset = at - (from + segment * t);
    return Dot(offset, offset);
}
struct ClearanceResult {
    float angle;
    bool limited;
};
// Preserve the wrist and elbow flex: only move the elbow around its analytic bend circle.
ClearanceResult ClearElbow(const BendCircle &circle, const std::array<Sphere, 2> &spheres,
                            const ElbowClearanceState *state, float seconds) {
    constexpr float pi = std::numbers::pi_v<float>;
    constexpr float step = pi / 72.0F;
    const auto wrap = [](float a) { return std::remainder(a, 2.0F * pi); };
    const auto clearance = [&](float angle) {
        const V elbow = circle.At(angle);
        float score = std::numeric_limits<float>::infinity();
        for (const auto &sphere : spheres) {
            if (sphere.radius > 0.0F) {
                score = std::min(score, std::sqrt(SquaredDistanceToSegment(sphere.center, elbow, circle.tip)) - sphere.radius);
            }
        }
        return score;
    };
    const bool hasPrevious = state && state->initialized && std::isfinite(state->bendAngle);
    const float previous = hasPrevious ? wrap(state->bendAngle) : 0.0F;
    const float preferredMargin = clearance(0);
    const float previousMargin = hasPrevious ? clearance(previous) : preferredMargin;
    if (preferredMargin >= 0.0F && std::abs(previous) < epsilon) {
        return {0.0F, false};
    }

    float best = 0.0F, bestMargin = preferredMargin;
    const auto cost = [&](float angle) {
        return std::abs(wrap(angle)) + (hasPrevious ? 0.4F * std::abs(wrap(angle - previous)) : 0.0F);
    };
    const auto consider = [&](float angle) {
        const float margin = clearance(angle);
        if ((margin >= 0.0F && (bestMargin < 0.0F || cost(angle) + 1.0e-5F < cost(best))) ||
            (margin < 0.0F && bestMargin < 0.0F && margin > bestMargin + 1.0e-6F)) {
            best = wrap(angle);
            bestMargin = margin;
        }
    };
    if (preferredMargin < 0.0F) {
        consider(previous);
        for (int n = 1; n <= 72; ++n) {
            consider(static_cast<float>(n) * step);
            if (n < 72) { consider(-static_cast<float>(n) * step); }
        }
        for (float increment = step * 0.5F; increment > step / 256.0F; increment *= 0.5F) {
            const float near = best;
            consider(near + increment);
            consider(near - increment);
        }
    }

    // Ease back toward the guide on the same clear arc, never through a blocker.
    // If a moving proxy already overlaps the previous pose, choose the nearest safe solution now.
    if (hasPrevious && previousMargin >= 0.0F && bestMargin >= 0.0F) {
        const float allowance = std::isfinite(seconds) ? std::clamp(seconds, 0.0F, 0.1F) * pi : 0.0F;
        const float travel = std::clamp(wrap(best - previous), -allowance, allowance);
        const int samples = std::max(1, static_cast<int>(std::ceil(std::abs(travel) / step)));
        float safe = previous;
        for (int k = 1; k <= samples; ++k) {
            const float next = previous + travel * static_cast<float>(k) / static_cast<float>(samples);
            if (clearance(next) < 0.0F) {
                // Stop at the boundary rather than sticking one sample away from it.
                float blocked = next;
                for (int i = 0; i < 8; ++i) {
                    const float midpoint = (safe + blocked) * 0.5F;
                    if (clearance(midpoint) >= 0.0F) { safe = midpoint; }
                    else { blocked = midpoint; }
                }
                break;
            }
            safe = next;
        }
        return {wrap(safe), false};
    }
    return {best, bestMargin < 0.0F};
}

struct Global {
    V position;
    Q rotation;
    float scale{1};
};

using Frames = std::array<Global, 256>;
SolveStatus ReadFrames(const AeGraphPose &pose, Frames &global) {
    if (pose.structSize < sizeof(AeGraphPose) || pose.boneCount == 0 || pose.boneCount > global.size() ||
        !pose.bones || !pose.local)
        return SolveStatus::InvalidSkeleton;
    for (std::uint32_t i = 0; i < pose.boneCount; ++i) {
        const auto &bone = pose.bones[i];
        const auto &local = pose.local[i];
        if (!bone.name || bone.parent < -1 || bone.parent >= static_cast<int>(i) || !Finite(local.position, 3) ||
            !Finite(local.rotation, 4) || !Finite(local.scale, 3) ||
            !std::isfinite(Dot(ReadQ(local.rotation), ReadQ(local.rotation))) ||
            Dot(ReadQ(local.rotation), ReadQ(local.rotation)) < epsilon)
            return SolveStatus::InvalidSkeleton;
        const auto [smallest, largest] = std::minmax({local.scale[0], local.scale[1], local.scale[2]});
        if (smallest <= epsilon || largest - smallest > uniformScaleTolerance * largest)
            return SolveStatus::UnsupportedScale;
        const float scale = local.scale[0] + (local.scale[1] - local.scale[0]) / 3.0F +
                            (local.scale[2] - local.scale[0]) / 3.0F;
        auto &out = global[i];
        out = {ReadV(local.position), Normalize(ReadQ(local.rotation)), scale};
        if (bone.parent >= 0) {
            const auto &parent = global[bone.parent];
            out.position = parent.position + Rotate(parent.rotation, out.position * parent.scale);
            out.rotation = Normalize(Mul(parent.rotation, out.rotation));
            out.scale *= parent.scale;
        }
        if (!std::isfinite(out.scale) || !std::isfinite(Dot(out.position, out.position)))
            return SolveStatus::InvalidSkeleton;
    }
    return SolveStatus::Applied;
}
Q AxisTurn(V unitAxis, float radians) {
    const float s = std::sin(radians * 0.5F);
    return {unitAxis.x * s, unitAxis.y * s, unitAxis.z * s, std::cos(radians * 0.5F)};
}
int FindUnique(const AeGraphPose &pose, const std::string &name) {
    int found = -1;
    for (std::uint32_t i = 0; i < pose.boneCount; ++i) {
        if (name != pose.bones[i].name)
            continue;
        if (found >= 0)
            return -1;
        found = static_cast<int>(i);
    }
    return found;
}
bool IsInChain(const AeGraphPose &pose, int index, int ancestor) {
    for (int i = index; i >= 0; i = pose.bones[i].parent)
        if (i == ancestor)
            return true;
    return false;
}
} // namespace

SolveStatus ApplyArm(AeGraphPose &pose, const ArmSettings &s,
                     ElbowClearanceState *clearanceState, float deltaSeconds) noexcept {
    if (!std::isfinite(s.weight) || !Finite(s.target, 3) || !Finite(s.orientation, 4) || !Finite(s.pole, 3) ||
        !std::isfinite(s.minimumBendDegrees) || !std::isfinite(s.maximumBendDegrees) || s.minimumBendDegrees < 0 ||
        s.maximumBendDegrees > 179.9F || s.minimumBendDegrees > s.maximumBendDegrees ||
        Dot(ReadQ(s.orientation), ReadQ(s.orientation)) < epsilon)
        return SolveStatus::InvalidSettings;
    if (s.headAim && (!s.anchored || !Finite(s.aimAxis, 3) || !std::isfinite(s.aimDistance) ||
                      s.aimDistance < 0.0F || !std::isfinite(Length(ReadV(s.aimAxis))) ||
                      Length(ReadV(s.aimAxis)) <= epsilon))
        return SolveStatus::InvalidSettings;
    const auto validProxy = [](const ClearanceProxy &proxy) {
        return std::isfinite(proxy.radius) && proxy.radius >= 0.0F && Finite(proxy.offset, 3) &&
               (proxy.radius == 0.0F || !proxy.bone.empty());
    };
    if (s.avoidBody && (!validProxy(s.face) || !validProxy(s.chest) ||
                        !std::isfinite(s.forearmRadius) || s.forearmRadius < 0.0F))
        return SolveStatus::InvalidSettings;
    if (s.weight <= 0) {
        if (clearanceState) { *clearanceState = {}; }
        return SolveStatus::Disabled;
    }
    Frames global{};
    const auto frames = ReadFrames(pose, global);
    if (frames != SolveStatus::Applied)
        return frames;
    int upper = -1, lower = -1, hand = -1, anchor = -1, poleFrame = -1, face = -1, chest = -1;
    for (std::uint32_t i = 0; i < pose.boneCount; ++i) {
        const auto &bone = pose.bones[i];
        const auto match = [&](const std::string &name, int &index) {
            if (name == bone.name) {
                if (index != -1)
                    return false;
                index = static_cast<int>(i);
            }
            return true;
        };
        if (!match(s.upper, upper) || !match(s.lower, lower) || !match(s.hand, hand) || !match(s.anchor, anchor) ||
            (!s.poleFrame.empty() && !match(s.poleFrame, poleFrame)) ||
            (s.avoidBody && ((s.face.radius > 0 && !match(s.face.bone, face)) ||
                             (s.chest.radius > 0 && !match(s.chest.bone, chest)))))
            return SolveStatus::InvalidSkeleton;
    }
    if (upper < 0 || lower < 0 || hand < 0 || (s.anchored && anchor < 0) ||
        (!s.poleFrame.empty() && poleFrame < 0) ||
        (s.avoidBody && ((s.face.radius > 0 && face < 0) || (s.chest.radius > 0 && chest < 0))))
        return SolveStatus::MissingBone;
    if (upper == lower || lower == hand || upper == hand || pose.bones[lower].parent != upper ||
        pose.bones[hand].parent != lower)
        return SolveStatus::InvalidSkeleton;
    // References inside the solved chain would move with the solve and feed back into its own target.
    for (const int ref : {s.anchored ? anchor : -1, poleFrame, face, chest})
        for (int i = ref; i >= 0; i = pose.bones[i].parent)
            if (i == upper)
                return SolveStatus::InvalidSkeleton;
    V target = ReadV(s.target);
    Q orientation = Normalize(ReadQ(s.orientation));
    if (s.anchored) {
        target = global[anchor].position + Rotate(global[anchor].rotation, target * global[anchor].scale);
        orientation = Normalize(Mul(global[anchor].rotation, orientation));
    }
    const auto &a = global[upper];
    const auto &b = global[lower];
    const auto &c = global[hand];
    const float l1 = Length(b.position - a.position), l2 = Length(c.position - b.position);
    if (!(l1 > epsilon) || !(l2 > epsilon) || !std::isfinite(l1 + l2))
        return SolveStatus::InvalidSkeleton;
    const auto reach = [&](float degrees) {
        return std::sqrt(
            std::max(0.0F, l1 * l1 + l2 * l2 + 2 * l1 * l2 * std::cos(degrees * std::numbers::pi_v<float> / 180)));
    };
    const float minimum = std::max(epsilon, reach(s.maximumBendDegrees));
    const float maximum = std::max(minimum, reach(s.minimumBendDegrees));
    bool aimAdjusted = false;
    if (s.headAim) {
        const auto &head = global[anchor];
        const V forward = Rotate(head.rotation, Unit(ReadV(s.aimAxis)));
        const float preferred = s.aimDistance * head.scale;
        if (!std::isfinite(preferred))
            return SolveStatus::InvalidSettings;
        const auto aimed = ReachableAimDistance(head.position - a.position, forward, preferred, minimum, maximum);
        if (!aimed)
            return SolveStatus::AimUnreachable;
        target = head.position + forward * *aimed;
        aimAdjusted = std::abs(*aimed - preferred) > epsilon;
    }
    const V delta = target - a.position;
    const float requested = Length(delta);
    if (!std::isfinite(requested))
        return SolveStatus::InvalidSettings;
    V direction = requested > epsilon ? delta * (1 / requested) : Unit(c.position - a.position);
    if (Length(direction) < epsilon)
        direction = Unit(b.position - a.position);
    const int poleReference = poleFrame >= 0 ? poleFrame : (s.anchored && s.poleAnchored ? anchor : -1);
    const V pole = poleReference >= 0 ? Rotate(global[poleReference].rotation, ReadV(s.pole)) : ReadV(s.pole);
    V bend = pole - direction * Dot(pole, direction);
    if (Length(bend) < epsilon) {
        const V old = b.position - a.position;
        bend = old - direction * Dot(old, direction);
    }
    bend = Length(bend) > epsilon ? Unit(bend) : Perpendicular(direction);
    const float distance = std::clamp(requested, minimum, maximum);
    const float along = (l1 * l1 - l2 * l2 + distance * distance) / (2 * distance);
    const float height = std::sqrt(std::max(0.0F, l1 * l1 - along * along));
    const V tip = a.position + direction * distance;
    const BendCircle circle{a.position + direction * along, bend, Unit(Cross(direction, bend)), tip, height};
    ClearanceResult adjustment{0.0F, false};
    if (s.avoidBody && (face >= 0 || chest >= 0)) {
        const auto sphere = [&](const int index, const ClearanceProxy &proxy) -> Sphere {
            if (index < 0) { return {}; }
            const auto &frame = global[index];
            return {frame.position + Rotate(frame.rotation, ReadV(proxy.offset) * frame.scale),
                    proxy.radius * frame.scale + s.forearmRadius * b.scale};
        };
        const std::array<Sphere, 2> spheres{sphere(face, s.face), sphere(chest, s.chest)};
        for (const auto &proxy : spheres)
            if (!std::isfinite(proxy.radius) || !std::isfinite(Dot(proxy.center, proxy.center)))
                return SolveStatus::InvalidSettings;
        adjustment = ClearElbow(circle, spheres, clearanceState, deltaSeconds);
    }
    const V elbow = circle.At(adjustment.angle);
    const Q rootGlobal = Normalize(Mul(Between(b.position - a.position, elbow - a.position), a.rotation));
    const Q midGlobal = Normalize(Mul(Between(c.position - b.position, tip - elbow), b.rotation));
    const int parent = pose.bones[upper].parent;
    const Q parentRotation = parent >= 0 ? global[parent].rotation : Q{};
    const Q rootLocal = Normalize(Mul(Inverse(parentRotation), rootGlobal));
    const Q midLocal = Normalize(Mul(Inverse(rootGlobal), midGlobal));
    const Q tipLocal = Normalize(Mul(Inverse(midGlobal), orientation));
    const float weight = std::clamp(s.weight, 0.0F, 1.0F);
    const Q outputs[]{Blend(Normalize(ReadQ(pose.local[upper].rotation)), rootLocal, weight),
                      Blend(Normalize(ReadQ(pose.local[lower].rotation)), midLocal, weight),
                      Blend(Normalize(ReadQ(pose.local[hand].rotation)), tipLocal, weight)};
    for (const Q q : outputs)
        if (!std::isfinite(Dot(q, q)))
            return SolveStatus::InvalidSettings;
    Write(pose.local[upper].rotation, outputs[0]);
    Write(pose.local[lower].rotation, outputs[1]);
    if (s.orientHand)
        Write(pose.local[hand].rotation, outputs[2]);
    if (clearanceState)
        *clearanceState = {adjustment.angle, s.avoidBody && (face >= 0 || chest >= 0)};
    if (adjustment.limited)
        return SolveStatus::ClearanceLimited;
    return aimAdjusted || std::abs(distance - requested) > epsilon ? SolveStatus::Clamped : SolveStatus::Applied;
}

SolveStatus ApplyPlantedTurn(AeGraphPose &pose, const PlantedTurnSettings &s, PlantedTurnState &state,
                             float deltaSeconds) noexcept {
    if (!std::isfinite(s.weight) || s.weight < 0.0F || s.weight > 1.0F ||
        !std::isfinite(deltaSeconds) || deltaSeconds < 0.0F ||
        !Finite(s.up, 3) || !Finite(s.forward, 3) ||
        !std::isfinite(s.startDegrees) || s.startDegrees < 0.0F || s.startDegrees >= 150.0F ||
        !std::isfinite(s.maxDegrees) || s.maxDegrees < 0.0F || s.maxDegrees > 45.0F ||
        !std::isfinite(s.speedDegrees) || s.speedDegrees <= 0.0F || s.speedDegrees > 360.0F)
        return SolveStatus::InvalidSettings;
    const V up = Unit(ReadV(s.up)), localForward = Unit(ReadV(s.forward));
    if (Length(up) < epsilon || Length(localForward) < epsilon)
        return SolveStatus::InvalidSettings;
    if (s.weight == 0.0F || s.maxDegrees == 0.0F) {
        if (deltaSeconds > 0.0F)
            state.yaw = 0.0F;
        return SolveStatus::Disabled;
    }
    Frames world{};
    const auto frames = ReadFrames(pose, world);
    if (frames != SolveStatus::Applied)
        return frames;
    const int pelvis = FindUnique(pose, s.pelvis), target = FindUnique(pose, s.target);
    if (pelvis < 0 || target < 0)
        return SolveStatus::MissingBone;
    if (IsInChain(pose, target, pelvis))
        return SolveStatus::InvalidSkeleton;

    struct Leg {
        int thigh, shin, ankle;
        float upperLength, lowerLength;
    };
    Leg legs[2]{};
    for (int i = 0; i < 2; ++i) {
        auto &l = legs[i];
        l = {FindUnique(pose, s.thigh[i]), FindUnique(pose, s.shin[i]), FindUnique(pose, s.foot[i]), 0.0F, 0.0F};
        if (l.thigh < 0 || l.shin < 0 || l.ankle < 0)
            return SolveStatus::MissingBone;
        if (l.thigh == pelvis || !IsInChain(pose, l.thigh, pelvis) ||
            pose.bones[l.shin].parent != l.thigh || pose.bones[l.ankle].parent != l.shin)
            return SolveStatus::InvalidSkeleton;
        l.upperLength = Length(world[l.shin].position - world[l.thigh].position);
        l.lowerLength = Length(world[l.ankle].position - world[l.shin].position);
        if (l.upperLength <= epsilon || l.lowerLength <= epsilon || !std::isfinite(l.upperLength + l.lowerLength))
            return SolveStatus::InvalidSkeleton;
    }
    if (IsInChain(pose, legs[0].thigh, legs[1].thigh) || IsInChain(pose, legs[1].thigh, legs[0].thigh))
        return SolveStatus::InvalidSkeleton;

    const int stable = s.stabilize.empty() ? -1 : FindUnique(pose, s.stabilize);
    if (!s.stabilize.empty() && stable < 0)
        return SolveStatus::MissingBone;
    if (stable >= 0 && (stable == pelvis || !IsInChain(pose, stable, pelvis) ||
        IsInChain(pose, stable, legs[0].thigh) || IsInChain(pose, stable, legs[1].thigh) ||
        IsInChain(pose, legs[0].thigh, stable) || IsInChain(pose, legs[1].thigh, stable)))
        return SolveStatus::InvalidSkeleton;

    const auto &root = world[pelvis];
    const auto flat = [&](V v) { return v - up * Dot(v, up); };
    const V from = Unit(flat(Rotate(root.rotation, localForward)));
    const V to = Unit(flat(world[target].position - root.position));
    constexpr float rad = std::numbers::pi_v<float> / 180.0F;
    const float heading = std::atan2(Dot(up, Cross(from, to)), Dot(from, to));
    const float magnitude = std::abs(heading);
    const float rear = std::clamp((magnitude - 150.0F * rad) / (29.0F * rad), 0.0F, 1.0F);
    const float rearFade = 1.0F - rear * rear * (3.0F - 2.0F * rear);
    const float contribution = std::max(0.0F, magnitude - s.startDegrees * rad);
    const float desired = std::copysign(std::min(contribution, s.maxDegrees * rad) * s.weight * rearFade, heading);
    const float previous = std::isfinite(state.yaw) ? state.yaw : 0.0F;
    const float step = std::min(deltaSeconds, 0.1F) * s.speedDegrees * rad;
    const float limited = std::clamp(previous + std::clamp(desired - previous, -step, step),
                                     -s.maxDegrees * s.weight * rad, s.maxDegrees * s.weight * rad);
    auto canPlant = [&](float yaw) {
        const Q turn = AxisTurn(up, yaw);
        for (const auto &l : legs) {
            const V newThigh = root.position + Rotate(turn, world[l.thigh].position - root.position);
            const float d = Length(world[l.ankle].position - newThigh);
            if (d < std::abs(l.upperLength - l.lowerLength) + epsilon ||
                d > l.upperLength + l.lowerLength - epsilon)
                return false;
        }
        return true;
    };
    float yaw = limited;
    if (!canPlant(yaw)) {
        // Give up the least amount of pelvis turn possible before giving up a plant.
        float at = 0.0F, out = 1.0F;
        for (int i = 0; i < 12; ++i) {
            const float mid = (at + out) * 0.5F;
            if (canPlant(limited * mid))
                at = mid;
            else
                out = mid;
        }
        yaw = at * limited;
    }
    if (std::abs(yaw) <= epsilon) {
        if (deltaSeconds > 0.0F)
            state.yaw = 0.0F;
        return limited == yaw ? SolveStatus::Applied : SolveStatus::Clamped;
    }

    const Q turn = AxisTurn(up, yaw);
    const Q pelvisRotation = Normalize(Mul(turn, root.rotation));
    const int pelvisParentIndex = pose.bones[pelvis].parent;
    const Q pelvisParent = pelvisParentIndex >= 0 ? world[pelvisParentIndex].rotation : Q{};
    Q hipLocal[2], kneeLocal[2], ankleLocal[2];
    for (int i = 0; i < 2; ++i) {
        const auto &l = legs[i];
        const auto &thigh = world[l.thigh], &shin = world[l.shin], &ankle = world[l.ankle];
        const V start = root.position + Rotate(turn, thigh.position - root.position);
        const V toFoot = ankle.position - start;
        const float d = Length(toFoot);
        const V direction = Unit(toFoot);
        const V originalUpper = shin.position - thigh.position;
        const V originalLower = ankle.position - shin.position;
        const V swingingUpper = Rotate(turn, originalUpper);
        const V swingingLower = Rotate(turn, originalLower);
        V pole = swingingUpper - direction * Dot(swingingUpper, direction);
        if (Length(pole) <= epsilon)
            pole = Perpendicular(direction);
        const float along = (l.upperLength*l.upperLength - l.lowerLength*l.lowerLength + d*d)/(2*d);
        const float height = std::sqrt(std::max(0.0F, l.upperLength*l.upperLength - along*along));
        const V newUpper = direction*along + Unit(pole)*height;
        const V newLower = toFoot - newUpper;
        const Q hipWorld = Normalize(Mul(Between(swingingUpper, newUpper), Mul(turn, thigh.rotation)));
        const Q kneeWorld = Normalize(Mul(Between(swingingLower, newLower), Mul(turn, shin.rotation)));
        const Q parentAfterTurn = Normalize(Mul(turn, world[pose.bones[l.thigh].parent].rotation));
        hipLocal[i] = Normalize(Mul(Inverse(parentAfterTurn), hipWorld));
        kneeLocal[i] = Normalize(Mul(Inverse(hipWorld), kneeWorld));
        ankleLocal[i] = Normalize(Mul(Inverse(kneeWorld), ankle.rotation));
        for (const Q q : {hipLocal[i], kneeLocal[i], ankleLocal[i]})
            if (!std::isfinite(Dot(q, q)))
                return SolveStatus::InvalidSettings;
    }
    Q stableLocal{};
    if (stable >= 0) {
        // Retain a look solved upstream: re-aiming after the pelvis has moved
        // would evaluate the rear threshold against a different forward axis.
        const Q stableParent = Normalize(Mul(turn, world[pose.bones[stable].parent].rotation));
        stableLocal = Normalize(Mul(Inverse(stableParent), world[stable].rotation));
        if (!std::isfinite(Dot(stableLocal, stableLocal)))
            return SolveStatus::InvalidSettings;
    }
    Write(pose.local[pelvis].rotation, Normalize(Mul(Inverse(pelvisParent), pelvisRotation)));
    if (stable >= 0)
        Write(pose.local[stable].rotation, stableLocal);
    for (int i = 0; i < 2; ++i) {
        const auto &l = legs[i];
        Write(pose.local[l.thigh].rotation, hipLocal[i]);
        Write(pose.local[l.shin].rotation, kneeLocal[i]);
        Write(pose.local[l.ankle].rotation, ankleLocal[i]);
    }
    if (deltaSeconds > 0.0F)
        state.yaw = yaw;
    return std::abs(yaw - limited) > epsilon ? SolveStatus::Clamped : SolveStatus::Applied;
}
const char *DescribeStatus(SolveStatus s) noexcept {
    switch (s) {
    case SolveStatus::Applied:
        return "Arm solved.";
    case SolveStatus::Clamped:
        return "Target limited by arm reach or elbow bend limits.";
    case SolveStatus::AimUnreachable:
        return "The forward head ray misses the arm reach; input pose preserved.";
    case SolveStatus::ClearanceLimited:
        return "No clear elbow/forearm bend found without moving the hand target; using best clearance.";
    case SolveStatus::Disabled:
        return "Weight is zero; input pose preserved.";
    case SolveStatus::InvalidSettings:
        return "Invalid target, orientation, weight or elbow limits; input pose preserved.";
    case SolveStatus::InvalidSkeleton:
        return "Invalid hierarchy, arm chain or transform; input pose preserved.";
    case SolveStatus::MissingBone:
        return "A configured bone was not found; input pose preserved.";
    case SolveStatus::UnsupportedScale:
        return "Positive uniform bone scale is required; input pose preserved.";
    }
    return "Unknown solver status.";
}
} // namespace AE::MotionRig
