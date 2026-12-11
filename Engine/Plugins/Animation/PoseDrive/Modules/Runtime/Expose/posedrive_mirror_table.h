// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include "posedrive_api.h"
#include "posedrive_database_builder.h"
#include "posedrive_feature_vector.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace AE::PoseDrive {

// A mirror table says which joints are each other's left and right and which plane the character is mirrored in. The
// pairs come from data, never from joint names, so any skeleton works. A mirrored copy of a clip is the clip with its
// world positions reflected in the plane and every paired joint reading the other side's motion: the database then
// also holds "this walk, with the other foot leading".
//
// Orientations are reflected too (the paired joints are taken to share one local-axis convention, as the engine's
// conformed Humanoid does).

enum class MirrorAxis : std::uint8_t {
    /// The plane x = 0: left and right are along X.
    X = 0,
    /// The plane z = 0.
    Z,
};

struct MirrorPair final {
    std::string left;
    std::string right;
};

struct MirrorTable final {
    MirrorAxis axis = MirrorAxis::X;
    std::vector<MirrorPair> pairs;
};

/// False with `problem` when a name is empty, a pair names one joint twice, or a joint is in two pairs.
[[nodiscard]] bool ValidateMirrorTable(const MirrorTable& table, std::string& problem);

/// The other joint of `joint`'s pair, or `joint` itself when it is in no pair (a centre joint).
[[nodiscard]] const std::string& MirrorPartner(const MirrorTable& table, const std::string& joint) noexcept;

/// `compiled` with each joint replaced by its partner, so a rig resolved from it poses the other side. False when the
/// table is invalid or pairs the schema's root joint.
[[nodiscard]] bool MirrorCompiled(const CompiledSchema& compiled, const PoseSchema& schema, const MirrorTable& table,
                                  CompiledSchema& out, std::string& problem);

/// Reflects an already sampled clip in the table's plane (positions, root facing and joint orientations).
void MirrorSampled(SampledClip& sampled, MirrorAxis axis) noexcept;

[[nodiscard]] std::string SerializeMirrorTable(const MirrorTable& table);
/// Strict: unknown fields, a wrong type or an invalid table are refused with `problem`.
[[nodiscard]] bool ParseMirrorTable(std::string_view jsonText, MirrorTable& out, std::string& problem);

/// One thing built from a clip: the clip itself, a time-warped copy, a mirrored copy, or both.
struct ClipVariant final {
    bool mirrored = false;
    float speed = 1.0F;
};

inline constexpr float kMinimumTimeWarp = 0.25F;
inline constexpr float kMaximumTimeWarp = 4.0F;

/// The clip, then its time-warped copies, then (when `addMirrored`) its mirror and the mirror's warped copies. Empty
/// with `problem` set when a warp is out of range, is 1 or repeats another.
[[nodiscard]] std::vector<ClipVariant> VariantsOf(const BuildClip& clip, std::string& problem);

struct VariantOutcome final {
    bool ok = true;
    /// True when the problem is a joint the clip's skeleton lacks (as opposed to a clip that cannot be sampled).
    bool missingJoint = false;
    std::string problem;
};

/// Samples one variant of `clip` into `out`: the rig is resolved (from the partner joints for a mirrored one), the clip
/// is posed `count` times at the variant's speed and reflected when mirrored. `mirror` may be null for a plain variant.
[[nodiscard]] VariantOutcome SampleVariant(const PoseClip& clip, const PoseSchema& schema, const CompiledSchema& compiled,
                                           const MirrorTable* mirror, const ClipVariant& variant, bool looping,
                                           std::uint32_t count, std::vector<WorldBone>& world, SampledClip& out);

/// How many samples the variant of a clip gives.
[[nodiscard]] std::uint32_t VariantSampleCount(const PoseClip& clip, const PoseSchema& schema, bool looping,
                                               const ClipVariant& variant) noexcept;

} // namespace AE::PoseDrive
