// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include "posedrive_clip.h"
#include "posedrive_schema.h"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

/// The one door between PoseDrive's editor and its runtime. The editor module includes this header and no other
/// PoseDrive runtime header: it never sees the search database, the builder, the index or the native library. What
/// crosses is plain values (a schema, clips, a summary) and small interfaces; everything the runtime does with them is
/// its own. A test keeps the editor to this rule.
namespace AE::PoseDrive::Api {

/// A schema to start from: the locomotion schema the plugin ships (feet, head, velocities, a trajectory).
[[nodiscard]] PoseSchema MakeStarterSchema();

/// The names the `.aeposedb` stores for how a database is packed and indexed.
[[nodiscard]] const std::vector<std::string>& QuantizationNames();
[[nodiscard]] const std::vector<std::string>& IndexNames();

/// One clip handed to a build: the clip, whether it loops, and the bits of the schema's tags it carries.
struct BuildClip final {
    std::shared_ptr<const PoseClip> clip;
    bool looping = false;
    std::uint32_t tags = 0U;
    /// Also build a left/right mirrored copy (needs `BuildRequest::mirrorPairs`).
    bool addMirrored = false;
    /// Also build a copy at each of these speeds (0.25 to 4, not 1).
    std::vector<float> timeWarps;
};

struct BuildRequest final {
    PoseSchema schema;
    /// "float32", "float16" or "uint8".
    std::string quantization = "float32";
    /// "auto", "linear", "kd" or "vp".
    std::string index = "auto";
    std::vector<BuildClip> clips;
    /// Where a successful build writes the database (`.pddb`).
    std::filesystem::path output;
    /// When the database already at `output` was made from exactly these inputs (its build key matches), do not build:
    /// the worker reports `BuildReport::upToDate` and the file is left alone.
    bool skipIfCurrent = false;
    /// Left and right joint names of each pair, and the plane ("x" or "z") the mirrored copies are reflected in.
    std::vector<std::pair<std::string, std::string>> mirrorPairs;
    std::string mirrorAxis = "x";
};

enum class BuildState : std::uint8_t {
    Pending = 0,
    Running,
    Succeeded,
    Failed,
    Cancelled,
};

struct BuildProgress final {
    BuildState state = BuildState::Pending;
    std::uint32_t clipsDone = 0U;
    std::uint32_t clipsTotal = 0U;
};

/// What a finished build says.
struct BuildReport final {
    bool ok = false;
    std::string message;
    std::uint32_t poses = 0U;
    std::uint32_t dimensions = 0U;
    /// Samples left out because an offset fell off the end of a clip that does not loop.
    std::uint32_t droppedSamples = 0U;
    /// The file was already current (`BuildRequest::skipIfCurrent`); nothing was built or written. `ok` is set too.
    bool upToDate = false;
};

/// A build running on a thread of its own. It owns what it reads, so the caller may drop its own references.
class IBuild {
public:
    virtual ~IBuild() = default;
    [[nodiscard]] virtual BuildProgress Progress() const = 0;
    [[nodiscard]] virtual bool IsFinished() const = 0;
    /// Stops the build after the step it is in.
    virtual void Cancel() noexcept = 0;
    virtual void Wait() = 0;
    /// Once finished: writes the database to `BuildRequest::output` (whole or not at all) and reports. False while the
    /// build is still running or when the report was taken already.
    [[nodiscard]] virtual bool Finish(BuildReport& report) = 0;
};

/// Starts a build; null when the request cannot start one (no clips).
[[nodiscard]] std::shared_ptr<IBuild> StartBuild(BuildRequest request);

/// Blocks until every build has finished. A plugin calls this before it unloads: a build's thread runs the plugin's code.
void WaitForBuilds();

/// One joint of a clip's skeleton at an instant, in the clip's own space.
struct PosedJoint final {
    float x = 0.0F;
    float y = 0.0F;
    float z = 0.0F;
    /// Index of the parent joint in the same list, or -1 for a root.
    std::int32_t parent = -1;
};

/// The clip's skeleton posed at `timeSeconds` (clamped, or wrapped when `looping`); empty for a clip with no skeleton.
[[nodiscard]] std::vector<PosedJoint> SamplePose(const PoseClip& clip, double timeSeconds, bool looping);

/// Mirrors sampled world-space joint positions for the editor viewport. The pair list is authored by the database;
/// missing pairs are ignored so partial source skeletons remain previewable.
void MirrorPreviewPose(std::span<PosedJoint> pose, std::span<const ClipBone> bones,
                       std::span<const std::pair<std::string, std::string>> pairs, bool reflectX) noexcept;

} // namespace AE::PoseDrive::Api
