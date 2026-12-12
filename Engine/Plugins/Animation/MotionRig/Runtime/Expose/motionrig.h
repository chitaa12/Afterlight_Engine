// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#pragma once
#include "ae_graph.h"
#include <string>

namespace AE::MotionRig {
// Positions in meters. Bone names match exactly; parent-local rotations use x,y,z,w.
struct ArmSettings final {
    std::string upper = "upperarm_l";
    std::string lower = "lowerarm_l";
    std::string hand = "hand_l";
    std::string anchor = "head";
    bool anchored = true;
    float target[3]{0.25F, -0.25F, 0.35F}; // anchor-local offset, or skeleton-space target
    float orientation[4]{0, 0, 0, 1};      // anchor-relative, or skeleton-space
    float pole[3]{0, -1, 0};               // skeleton-space elbow direction (not a point)
    bool poleAnchored = false;             // rotate elbow direction with the anchor when enabled
    float weight = 1.0F;
    float minimumBendDegrees = 1.0F; // 0 = straight
    float maximumBendDegrees = 155.0F;
    bool orientHand = true;
    bool headAim = false;                  // Hand Anchor: use a ray from the anchor instead of target XYZ.
    float aimAxis[3]{0, 0, 1};             // Configurable forward direction in anchor-local space.
    float aimDistance = 0.4F;              // Preferred distance in anchor-local meters.
};
enum class SolveStatus { Applied, Clamped, Disabled, InvalidSettings, InvalidSkeleton, MissingBone, UnsupportedScale, AimUnreachable };
// Reentrant, allocation-free, bounded to 256 bones. Failure never mutates the input.
// Positive uniform scale is supported; shear, negative and nonuniform scale pass through unchanged.
[[nodiscard]] SolveStatus ApplyArm(AeGraphPose &pose, const ArmSettings &settings) noexcept;
[[nodiscard]] const char *DescribeStatus(SolveStatus status) noexcept;
} // namespace AE::MotionRig
