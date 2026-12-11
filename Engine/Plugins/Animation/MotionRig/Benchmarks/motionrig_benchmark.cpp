// Copyright (c) 2026 Westward Studio. All Rights Reserved.
// Standalone CPU measurement; run a Release build with sanitizers disabled for representative numbers.
#include "motionrig.h"
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <vector>

namespace {
void Run(const std::uint32_t boneCount, const std::uint32_t characters) {
    std::vector<AeGraphPoseBone> bones(boneCount);
    std::vector<AeBoneTransform> local(boneCount);
    bones[0] = {"upperarm_l", -1};
    bones[1] = {"lowerarm_l", 0};
    bones[2] = {"hand_l", 1};
    bones[3] = {"head", -1};
    for (std::uint32_t i = 4; i < boneCount; ++i)
        bones[i] = {"extra", -1};
    for (auto &transform : local) {
        transform.rotation[3] = 1;
        transform.scale[0] = transform.scale[1] = transform.scale[2] = 1;
    }
    local[1].position[0] = local[2].position[0] = 1;
    AE::MotionRig::ArmSettings settings;
    settings.target[0] = 1;
    settings.target[1] = 1;
    settings.target[2] = 0;
    settings.pole[1] = 1;
    AeGraphPose pose{sizeof(AeGraphPose), boneCount, bones.data(), local.data()};
    constexpr std::uint32_t frames = 1000;
    std::uint64_t applied = 0;
    const auto start = std::chrono::steady_clock::now();
    for (std::uint32_t frame = 0; frame < frames; ++frame) {
        for (std::uint32_t character = 0; character < characters; ++character) {
            applied += AE::MotionRig::ApplyArm(pose, settings) == AE::MotionRig::SolveStatus::Applied;
        }
    }
    const auto elapsed = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count();
    std::printf("bones=%u characters=%u calls=%llu total_ms=%.3f us_per_call=%.3f ms_per_frame=%.4f\n", boneCount,
                characters, static_cast<unsigned long long>(applied), elapsed / 1000, elapsed / (frames * characters),
                elapsed / (frames * 1000));
}
} // namespace
int main() {
    Run(4, 1);
    Run(64, 100);
    Run(256, 100);
}
