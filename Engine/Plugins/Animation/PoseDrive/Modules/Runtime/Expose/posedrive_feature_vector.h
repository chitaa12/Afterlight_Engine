// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include "posedrive_clip.h"
#include "posedrive_native.h"
#include "posedrive_schema.h"

#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <string>
#include <vector>

namespace AE::PoseDrive {

// What turns a clip into the numbers a feature row is read from: the skeleton posed at each sample time, the root's
// ground position and facing, and the position (and, when a channel needs it, the orientation) of each joint the
// schema names. The builder uses it for every clip; the pose history uses the same pose reading for the live character.

struct Scale3 final {
    float x = 1.0F;
    float y = 1.0F;
    float z = 1.0F;
};

/// A bone in the clip's space.
struct WorldBone final {
    Math::Vector3 position;
    Math::Quaternion rotation;
    Scale3 scale;
};

/// The skeleton posed at `time`, each bone in the clip's space. False when the clip cannot be sampled.
[[nodiscard]] bool PoseSkeleton(const PoseClip& clip, double time, bool looping, std::vector<LocalTransform>& local,
                                std::vector<WorldBone>& world);

/// The clip's skeleton resolved against the schema: which rest bone each joint is.
struct ClipRig final {
    std::uint32_t rootBone = 0U;
    std::vector<std::uint32_t> jointBones;
};

/// Exact authored names take precedence. For the starter humanoid slots only, accept an unambiguous
/// retarget/import spelling. Never substitute the first bone or silently choose between two rigs.
[[nodiscard]] std::optional<std::uint32_t> FindSchemaJoint(std::span<const ClipBone> bones, std::string_view name,
                                                          std::string* problem = nullptr);

/// False with `problem` when the clip's skeleton lacks the root joint or a joint the schema names.
[[nodiscard]] bool ResolveRig(const PoseClip& clip, const PoseSchema& schema, const CompiledSchema& compiled, ClipRig& out,
                              std::string& problem);

/// How many samples a clip gives at `rate`: a looping clip's end is its start, so that sample is not repeated.
[[nodiscard]] std::uint32_t SampleCountFor(double duration, float rate, bool looping) noexcept;

/// One clip resampled in the space the feature channels read.
struct SampledClip final {
    std::uint32_t sampleCount = 0U;
    std::uint32_t jointCount = 0U;
    std::vector<float> rootPosition;
    std::vector<float> rootForward;
    std::vector<float> jointPosition;
    /// Filled only when a block of the schema reads orientations.
    std::vector<float> jointRotation;
    /// The series of the schema's marker and curve blocks (`signalCount` per sample); empty when it has none.
    std::uint32_t signalCount = 0U;
    std::vector<float> signals;

    [[nodiscard]] Native::ClipSamples View(bool looping) const noexcept;
};

/// `ok` is true, or `problem` says what is wrong with the clip.
struct SampleOutcome final {
    bool ok = true;
    std::string problem;
};

/// Poses `count` samples of `clip` at the schema's rate. `world` is scratch the caller keeps between clips. A `speed`
/// other than 1 plays the clip that much faster: sample `i` poses the clip at `i / rate * speed` seconds.
[[nodiscard]] SampleOutcome SampleClip(const PoseClip& clip, const PoseSchema& schema, const CompiledSchema& compiled,
                                       const ClipRig& rig, bool looping, std::uint32_t count, std::vector<WorldBone>& world,
                                       SampledClip& out, double speed = 1.0);

} // namespace AE::PoseDrive
