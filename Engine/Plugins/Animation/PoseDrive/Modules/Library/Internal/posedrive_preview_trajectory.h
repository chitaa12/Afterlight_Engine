// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#pragma once

#include "ae_viewport.h"
#include "posedrive_feature_vector.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <numbers>
#include <optional>
#include <vector>

namespace AE::PoseDrive {

struct PreviewTrajectorySample final {
    double offset = 0.0;
    float x = 0.0F;
    float z = 0.0F;
    bool position = false;
    std::optional<std::array<float, 2>> facing;
};

enum class TrajectoryInk { Clip, Query, Continuing, Selected };

[[nodiscard]] inline std::vector<AeViewLine> DrawPreviewTrajectory(
    const std::vector<PreviewTrajectorySample>& samples, const float columnX = 0.0F,
    const TrajectoryInk ink = TrajectoryInk::Clip) {
    using Colour = std::array<float, 3>;
    constexpr Colour kSlate{0.34F, 0.40F, 0.47F};
    constexpr Colour kTeal{0.08F, 0.43F, 0.52F};
    constexpr Colour kCyan{0.08F, 0.53F, 0.69F};
    constexpr Colour kCopper{0.69F, 0.36F, 0.14F};
    constexpr Colour kJade{0.17F, 0.52F, 0.38F};
    constexpr Colour kAnchor{0.19F, 0.25F, 0.31F};
    constexpr float kHeight = 0.045F;
    constexpr std::size_t kMaxLines = 16384U;
    const auto colour = [&](const double time) {
        switch (ink) {
        case TrajectoryInk::Query: return kCyan;
        case TrajectoryInk::Continuing: return kCopper;
        case TrajectoryInk::Selected: return kJade;
        case TrajectoryInk::Clip: return time < 0.0 ? kSlate : kTeal;
        }
        return kTeal;
    };
    std::vector<AeViewLine> lines;
    const auto line = [&](const float ax, const float az, const float bx, const float bz, const Colour& c, const float px) {
        const float length = std::hypot(ax - bx, az - bz);
        if (lines.size() < kMaxLines && std::isfinite(length) && length > 1.0e-5F) {
            lines.push_back({{ax + columnX, kHeight, az}, {bx + columnX, kHeight, bz}, {c[0], c[1], c[2]}, px});
        }
    };

    // Ink is also encoded by shape: a dashed history/continuation, a fine query,
    // and a broad selected path that stays visible underneath a coincident query.
    float phase = 0.0F;
    const auto rail = [&](const float x0, const float z0, const float x1, const float z1, const double endTime) {
        const auto c = colour(endTime);
        const float width = ink == TrajectoryInk::Selected ? 3.7F : ink == TrajectoryInk::Continuing ? 5.2F :
                            ink == TrajectoryInk::Query ? 1.8F : endTime <= 0.0 ? 1.5F : 2.1F;
        const bool dashed = ink == TrajectoryInk::Continuing || (ink == TrajectoryInk::Clip && endTime <= 0.0);
        if (!dashed) {
            line(x0, z0, x1, z1, c, width);
            phase = 0.0F;
            return;
        }
        const float length = std::hypot(x1 - x0, z1 - z0);
        if (!std::isfinite(length) || length <= 1.0e-5F) return;
        // Use metric dashes but coarsen very long spans to bound work.
        const float period = std::max(0.18F, length / 128.0F);
        phase = std::fmod(phase, period);
        const float dash = period * 0.56F;
        for (float p = -phase; p < length && lines.size() < kMaxLines; p += period) {
            const float start = std::clamp(p / length, 0.0F, 1.0F);
            const float end = std::clamp((p + dash) / length, 0.0F, 1.0F);
            if (end <= start) continue;
            line(std::lerp(x0, x1, start), std::lerp(z0, z1, start),
                 std::lerp(x0, x1, end), std::lerp(z0, z1, end), c, width);
        }
        phase = std::fmod(phase + length, period);
    };

    const PreviewTrajectorySample* previous = nullptr;
    for (const auto& point : samples) {
        const auto [time, x, z, position, facing] = point;
        if (!position || !std::isfinite(x) || !std::isfinite(z) || !std::isfinite(time)) continue;
        if (previous != nullptr) {
            if (previous->offset < 0.0 && time > 0.0 && ink == TrajectoryInk::Clip) {
                const float at = static_cast<float>(-previous->offset / (time - previous->offset));
                const float midX = std::lerp(previous->x, x, at), midZ = std::lerp(previous->z, z, at);
                rail(previous->x, previous->z, midX, midZ, 0.0);
                rail(midX, midZ, x, z, time);
            } else {
                rail(previous->x, previous->z, x, z, time);
            }
        }
        previous = &point;
    }

    // Keep time samples quieter than the rail. Only the shared origin gets the diamond;
    // the small forward chevrons remain real facing data, not arrows inferred from path direction.
    for (const auto& point : samples) {
        const auto [time, x, z, position, facing] = point;
        if (!std::isfinite(x) || !std::isfinite(z) || !std::isfinite(time)) continue;
        const auto c = colour(time);
        if (position && std::fabs(time) < 1.0e-5) {
            const float r = ink == TrajectoryInk::Query || ink == TrajectoryInk::Clip ? 0.085F : 0.0F;
            if (r > 0.0F) {
                line(x-r,z,x,z+r,kAnchor,1.9F); line(x,z+r,x+r,z,kAnchor,1.9F);
                line(x+r,z,x,z-r,kAnchor,1.9F); line(x,z-r,x-r,z,kAnchor,1.9F);
            }
        } else if (position) {
            const float half = ink == TrajectoryInk::Selected ? 0.06F : 0.04F;
            const float dx = facing ? -(*facing)[1] : 1.0F;
            const float dz = facing ? (*facing)[0] : 0.0F;
            line(x-dx*half,z-dz*half,x+dx*half,z+dz*half,c,2.1F);
        }
        if (facing) {
            const auto [dx, dz] = *facing;
            const float len = std::hypot(dx, dz);
            if (!(len > 1.0e-5F) || !std::isfinite(len)) continue;
            const float u = dx / len, v = dz / len;
            constexpr float r = 0.16F, head = 0.07F, wing = 0.038F;
            const float tx = x + r*u, tz = z + r*v;
            if (!position) line(x,z,tx,tz,c,1.6F);
            line(tx,tz,tx-head*u-wing*v,tz-head*v+wing*u,c,1.6F);
            line(tx,tz,tx-head*u+wing*v,tz-head*v-wing*u,c,1.6F);
        }
    }
    return lines;
}

[[nodiscard]] inline std::vector<AeViewLine> PreviewTrajectory(
    const PoseClip& clip, const PoseSchema& schema, const double time, const bool looping,
    const float columnX = 0.0F, const bool mirrorX = false, const bool mirrorZ = false) {
    if (!std::isfinite(time)) return {};
    std::map<float, unsigned> offsets;
    constexpr unsigned kPosition = 1U;
    constexpr unsigned kFacing = 2U;
    for (const auto& channel : schema.channels) {
        const auto flag = channel.kind == ChannelKind::TrajectoryPosition ? kPosition :
                          channel.kind == ChannelKind::TrajectoryFacing ? kFacing : 0U;
        if (!flag) continue;
        for (const float offset : channel.offsetsSeconds) {
            if (std::isfinite(offset)) offsets[offset] |= flag;
        }
        if (flag == kPosition && std::ranges::any_of(channel.offsetsSeconds, [](float x) { return std::isfinite(x); })) {
            offsets[0.0F] |= kPosition;
        }
    }
    if (offsets.empty()) return {};
    const auto& bones = clip.Bones();
    const auto root = FindSchemaJoint(bones, schema.rootJoint);
    const auto base = std::ranges::find_if(bones, [](const ClipBone& b) { return b.parent < 0; });
    if (!root || base == bones.end()) return {};
    const auto rootIndex = static_cast<std::size_t>(*root);
    const auto baseIndex = static_cast<std::size_t>(base - bones.begin());
    const double duration = clip.Duration();
    std::vector<LocalTransform> local;
    std::vector<WorldBone> world;
    if (!PoseSkeleton(clip, time, looping, local, world) || std::max(rootIndex, baseIndex) >= world.size()) return {};
    // Match the in-place skeleton's ground origin, even if the schema root is a child of the clip root.
    const auto origin = world[baseIndex].position;
    const double currentCycle = looping && duration > 0.0 ? std::floor(time / duration) : 0.0;
    Math::Vector3 cycleDelta{};
    if (looping && std::isfinite(duration) && duration > 0.0 &&
        PoseSkeleton(clip, 0.0, false, local, world) && rootIndex < world.size()) {
        const auto start = world[rootIndex].position;
        if (PoseSkeleton(clip, duration, false, local, world) && rootIndex < world.size()) {
            const auto end = world[rootIndex].position;
            cycleDelta = {end.x - start.x, end.y - start.y, end.z - start.z};
        }
    }
    std::vector<PreviewTrajectorySample> samples;
    samples.reserve(offsets.size());
    for (const auto& [offset, flags] : offsets) {
        const double sampleTime = time + offset;
        if (!PoseSkeleton(clip, sampleTime, looping, local, world) || rootIndex >= world.size()) continue;
        const float cycles = looping && duration > 0.0 ? static_cast<float>(std::floor(sampleTime / duration) - currentCycle) : 0.0F;
        const auto& bone = world[rootIndex];
        const float x = (bone.position.x - origin.x + cycles * cycleDelta.x) * (mirrorX ? -1.0F : 1.0F);
        const float z = (bone.position.z - origin.z + cycles * cycleDelta.z) * (mirrorZ ? -1.0F : 1.0F);
        if (!std::isfinite(x) || !std::isfinite(z)) continue;
        PreviewTrajectorySample point{offset, x, z, (flags & kPosition) != 0U, std::nullopt};
        if (flags & kFacing) {
            const auto direction = Math::RotateVector(bone.rotation, schema.forwardAxis);
            const float length = std::hypot(direction.x, direction.z);
            if (std::isfinite(length) && length > 1.0e-5F) {
                point.facing = std::array{direction.x / length * (mirrorX ? -1.0F : 1.0F),
                                          direction.z / length * (mirrorZ ? -1.0F : 1.0F)};
            }
        }
        samples.push_back(point);
    }
    return DrawPreviewTrajectory(samples, columnX);
}

} // namespace AE::PoseDrive
