// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "posedrive_feature_vector.h"

#include "posedrive_clip_markers.h"

#include <algorithm>
#include <utility>
#include <cmath>
#include <string_view>
#include <unordered_map>

namespace AE::PoseDrive {

namespace {
constexpr float kMinimumForwardLength = 1.0e-4F;
// Whole bone names only: "AEI_Foot_LE", "Root", twist bones, sockets, etc. are not aliases.
// Custom schema joints still use exact authored names; this is not a heuristic humanoid retargeter.
enum class Slot { None, Hips, LeftFoot, RightFoot, Head };

constexpr bool EqualAsciiFold(const std::string_view a, const std::string_view b) noexcept {
    const auto fold = [](const char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a' - 'A')) : c; };
    return std::ranges::equal(a, b, {}, fold, fold);
}

Slot StarterSlot(std::string_view name) noexcept {
    if (const auto i = name.find_last_of(":|"); i != std::string_view::npos) name.remove_prefix(i + 1U);
    constexpr std::string_view prefix = "mixamorig";
    if (EqualAsciiFold(name.substr(0, prefix.size()), prefix)) {
        name.remove_prefix(prefix.size());
        if (name.starts_with('_')) name.remove_prefix(1);
    }
    static constexpr std::pair<std::string_view, Slot> names[] = {
        {"Hips", Slot::Hips}, {"Hip", Slot::Hips}, {"Pelvis", Slot::Hips}, {"AE_Hips_CE", Slot::Hips},
        {"LeftFoot", Slot::LeftFoot}, {"Foot_L", Slot::LeftFoot}, {"Foot.L", Slot::LeftFoot}, {"AE_Foot_LE", Slot::LeftFoot},
        {"RightFoot", Slot::RightFoot}, {"Foot_R", Slot::RightFoot}, {"Foot.R", Slot::RightFoot}, {"AE_Foot_RE", Slot::RightFoot},
        {"Head", Slot::Head}, {"AE_Head_CE", Slot::Head},
    };
    for (const auto& [spelling, slot] : names) if (EqualAsciiFold(name, spelling)) return slot;
    return Slot::None;
}

std::optional<std::uint32_t> FindAlias(const std::span<const ClipBone> bones, const std::string_view name,
                                       std::string* problem) {
    const Slot slot = StarterSlot(name);
    std::optional<std::uint32_t> match;
    if (slot != Slot::None) {
        for (std::uint32_t i = 0; i < bones.size(); ++i) {
            if (StarterSlot(bones[i].name) != slot) continue;
            if (match) {
                if (problem) *problem = "Joint \"" + std::string(name) + "\" matches both \"" + bones[*match].name +
                    "\" and \"" + bones[i].name + "\". Set the exact bone name in the schema.";
                return std::nullopt;
            }
            match = i;
        }
    }
    if (!match && problem) *problem = "The clip's skeleton has no joint matching \"" + std::string(name) +
        "\". Check the clip's rest skeleton or set its exact bone name in the schema.";
    return match;
}
} // namespace

std::optional<std::uint32_t> FindSchemaJoint(const std::span<const ClipBone> bones, const std::string_view name,
                                             std::string* problem) {
    const auto exact = std::ranges::find(bones, name, &ClipBone::name);
    if (exact != bones.end()) return static_cast<std::uint32_t>(exact - bones.begin());
    return FindAlias(bones, name, problem);
}

bool ResolveRig(const PoseClip& clip, const PoseSchema& schema, const CompiledSchema& compiled,
                ClipRig& out, std::string& problem) {
    // Keep exact lookups inexpensive even for a large non-humanoid schema.
    const auto& bones = clip.Bones();
    std::unordered_map<std::string_view, std::uint32_t> byName;
    for (std::uint32_t i = 0; i < bones.size(); ++i) byName.emplace(bones[i].name, i);
    const auto find = [&](const std::string& name) -> std::optional<std::uint32_t> {
        if (const auto it = byName.find(name); it != byName.end()) return it->second;
        return FindAlias(bones, name, &problem);
    };
    const auto root = find(schema.rootJoint);
    if (!root) return false;
    ClipRig rig;
    rig.rootBone = *root;
    rig.jointBones.reserve(compiled.joints.size());
    for (const auto& joint : compiled.joints) {
        const auto bone = find(joint);
        if (!bone) return false;
        rig.jointBones.push_back(*bone);
    }
    out = std::move(rig);
    return true;
}

/// How many samples a clip gives at `rate`: a looping clip's end is its start, so that sample is not repeated.
std::uint32_t SampleCountFor(const double duration, const float rate, const bool looping) noexcept {
    const double scaled = duration * static_cast<double>(rate);
    if (looping) {
        return static_cast<std::uint32_t>(std::max(1.0, std::round(scaled)));
    }
    return static_cast<std::uint32_t>(std::floor(scaled + 1.0e-4)) + 1U;
}

/// The skeleton posed at `time`, each bone in the clip's space. False when the clip cannot be sampled.
bool PoseSkeleton(const PoseClip& clip, const double time, const bool looping, std::vector<LocalTransform>& local,
                  std::vector<WorldBone>& world) {
    if (!clip.SampleLocal(time, looping, local)) {
        return false;
    }
    const std::vector<ClipBone>& bones = clip.Bones();
    if (local.size() != bones.size()) {
        return false;
    }
    world.resize(bones.size());
    for (std::size_t i = 0U; i < bones.size(); ++i) {
        const LocalTransform& pose = local[i];
        if (bones[i].parent < 0) {
            world[i] = WorldBone{pose.position, pose.rotation, Scale3{pose.scale.x, pose.scale.y, pose.scale.z}};
            continue;
        }
        const WorldBone& parent = world[static_cast<std::size_t>(bones[i].parent)];
        const Math::Vector3 scaled{pose.position.x * parent.scale.x, pose.position.y * parent.scale.y,
                                   pose.position.z * parent.scale.z};
        const Math::Vector3 offset = Math::RotateVector(parent.rotation, scaled);
        world[i] = WorldBone{Math::Vector3{parent.position.x + offset.x, parent.position.y + offset.y,
                                           parent.position.z + offset.z},
                             Math::Multiply(parent.rotation, pose.rotation),
                             Scale3{parent.scale.x * pose.scale.x, parent.scale.y * pose.scale.y,
                                    parent.scale.z * pose.scale.z}};
    }
    return true;
}


Native::ClipSamples SampledClip::View(const bool looping) const noexcept {
    Native::ClipSamples view;
    view.sampleCount = sampleCount;
    view.jointCount = jointCount;
    view.looping = looping;
    view.rootPosition = rootPosition;
    view.rootForward = rootForward;
    view.jointPosition = jointPosition;
    view.jointRotation = jointRotation;
    view.signalCount = signalCount;
    view.signals = signals;
    return view;
}

SampleOutcome SampleClip(const PoseClip& clip, const PoseSchema& schema, const CompiledSchema& compiled, const ClipRig& rig,
                         const bool looping, const std::uint32_t count, std::vector<WorldBone>& world, SampledClip& out,
                         const double speed) {
    out = SampledClip{};
    out.sampleCount = count;
    out.jointCount = static_cast<std::uint32_t>(rig.jointBones.size());
    const bool needsRotation = std::any_of(compiled.blocks.begin(), compiled.blocks.end(),
                                           [](const FeatureBlock& block) { return ChannelKindReadsOrientation(block.kind); });
    out.rootPosition.reserve(static_cast<std::size_t>(count) * 3U);
    out.rootForward.reserve(static_cast<std::size_t>(count) * 2U);
    out.jointPosition.reserve(static_cast<std::size_t>(count) * rig.jointBones.size() * 3U);
    if (needsRotation) {
        out.jointRotation.reserve(static_cast<std::size_t>(count) * rig.jointBones.size() * 4U);
    }
    std::vector<LocalTransform> local;
    float lastX = 0.0F;
    float lastZ = 1.0F;
    for (std::uint32_t i = 0U; i < count; ++i) {
        const double time = static_cast<double>(i) / static_cast<double>(schema.sampleRate) * speed;
        if (!PoseSkeleton(clip, time, looping, local, world)) {
            return {false, "The clip could not be sampled."};
        }
        const WorldBone& root = world[rig.rootBone];
        const Math::Vector3 facing = Math::RotateVector(root.rotation, schema.forwardAxis);
        if (!Math::IsFinite(root.position) || !Math::IsFinite(facing)) {
            return {false, "The clip poses the root at a non-finite value."};
        }
        const float length = std::sqrt(facing.x * facing.x + facing.z * facing.z);
        if (length >= kMinimumForwardLength) {
            lastX = facing.x / length;
            lastZ = facing.z / length;
        }
        out.rootPosition.insert(out.rootPosition.end(), {root.position.x, root.position.y, root.position.z});
        out.rootForward.insert(out.rootForward.end(), {lastX, lastZ});
        for (const std::uint32_t bone : rig.jointBones) {
            const Math::Vector3& at = world[bone].position;
            out.jointPosition.insert(out.jointPosition.end(), {at.x, at.y, at.z});
            if (needsRotation) {
                Math::Quaternion q = world[bone].rotation;
                const float magnitude = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
                if (!std::isfinite(magnitude) || magnitude < 1.0e-6F) {
                    return {false, "The clip poses a joint with a rotation that cannot be normalized."};
                }
                q = Math::Quaternion{q.x / magnitude, q.y / magnitude, q.z / magnitude, q.w / magnitude};
                out.jointRotation.insert(out.jointRotation.end(), {q.x, q.y, q.z, q.w});
            }
        }
    }
    out.signalCount = static_cast<std::uint32_t>(compiled.signals.size());
    if (std::string problem; !ComputeSignals(clip, compiled, schema.sampleRate, looping, count, speed, out.signals, problem)) {
        return {false, problem};
    }
    return {};
}

} // namespace AE::PoseDrive
