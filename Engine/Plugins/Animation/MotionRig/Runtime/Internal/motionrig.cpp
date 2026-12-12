// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#include "motionrig.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <numbers>
#include <optional>

namespace AE::MotionRig {
namespace {
constexpr float epsilon = 1.0e-6F;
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

struct Global {
    V position;
    Q rotation;
    float scale{1};
};
} // namespace

SolveStatus ApplyArm(AeGraphPose &pose, const ArmSettings &s) noexcept {
    if (!std::isfinite(s.weight) || !Finite(s.target, 3) || !Finite(s.orientation, 4) || !Finite(s.pole, 3) ||
        !std::isfinite(s.minimumBendDegrees) || !std::isfinite(s.maximumBendDegrees) || s.minimumBendDegrees < 0 ||
        s.maximumBendDegrees > 179.9F || s.minimumBendDegrees > s.maximumBendDegrees ||
        Dot(ReadQ(s.orientation), ReadQ(s.orientation)) < epsilon)
        return SolveStatus::InvalidSettings;
    if (s.headAim && (!s.anchored || !Finite(s.aimAxis, 3) || !std::isfinite(s.aimDistance) ||
                      s.aimDistance < 0.0F || !std::isfinite(Length(ReadV(s.aimAxis))) ||
                      Length(ReadV(s.aimAxis)) <= epsilon))
        return SolveStatus::InvalidSettings;
    if (s.weight <= 0)
        return SolveStatus::Disabled;
    if (pose.structSize < sizeof(AeGraphPose) || pose.boneCount == 0 || pose.boneCount > 256 || !pose.bones ||
        !pose.local)
        return SolveStatus::InvalidSkeleton;
    std::array<Global, 256> global{};
    int upper = -1, lower = -1, hand = -1, anchor = -1;
    for (uint32_t i = 0; i < pose.boneCount; ++i) {
        const auto &bone = pose.bones[i];
        const auto &local = pose.local[i];
        if (!bone.name || bone.parent < -1 || bone.parent >= static_cast<int>(i) || !Finite(local.position, 3) ||
            !Finite(local.rotation, 4) || !Finite(local.scale, 3) ||
            Dot(ReadQ(local.rotation), ReadQ(local.rotation)) < epsilon)
            return SolveStatus::InvalidSkeleton;
        const float scale = local.scale[0];
        if (scale <= epsilon || std::abs(scale - local.scale[1]) > epsilon * scale ||
            std::abs(scale - local.scale[2]) > epsilon * scale)
            return SolveStatus::UnsupportedScale;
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
        const auto match = [&](const std::string &name, int &index) {
            if (name == bone.name) {
                if (index != -1)
                    return false;
                index = static_cast<int>(i);
            }
            return true;
        };
        if (!match(s.upper, upper) || !match(s.lower, lower) || !match(s.hand, hand) || !match(s.anchor, anchor))
            return SolveStatus::InvalidSkeleton;
    }
    if (upper < 0 || lower < 0 || hand < 0 || (s.anchored && anchor < 0))
        return SolveStatus::MissingBone;
    if (upper == lower || lower == hand || upper == hand || pose.bones[lower].parent != upper ||
        pose.bones[hand].parent != lower)
        return SolveStatus::InvalidSkeleton;
    // An anchor inside the solved chain would move as a consequence of its own target.
    if (s.anchored)
        for (int i = anchor; i >= 0; i = pose.bones[i].parent)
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
    const V pole = s.anchored && s.poleAnchored ? Rotate(global[anchor].rotation, ReadV(s.pole)) : ReadV(s.pole);
    V bend = pole - direction * Dot(pole, direction);
    if (Length(bend) < epsilon) {
        const V old = b.position - a.position;
        bend = old - direction * Dot(old, direction);
    }
    bend = Length(bend) > epsilon ? Unit(bend) : Perpendicular(direction);
    const float distance = std::clamp(requested, minimum, maximum);
    const float along = (l1 * l1 - l2 * l2 + distance * distance) / (2 * distance);
    const float height = std::sqrt(std::max(0.0F, l1 * l1 - along * along));
    const V elbow = a.position + direction * along + bend * height;
    const V tip = a.position + direction * distance;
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
    return aimAdjusted || std::abs(distance - requested) > epsilon ? SolveStatus::Clamped : SolveStatus::Applied;
}
const char *DescribeStatus(SolveStatus s) noexcept {
    switch (s) {
    case SolveStatus::Applied:
        return "Arm solved.";
    case SolveStatus::Clamped:
        return "Target limited by arm reach or elbow bend limits.";
    case SolveStatus::AimUnreachable:
        return "The forward head ray misses the arm reach; input pose preserved.";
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
