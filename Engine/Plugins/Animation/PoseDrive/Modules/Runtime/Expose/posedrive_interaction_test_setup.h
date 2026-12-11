// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include "posedrive_pair_math.h"

#include <cstdint>
#include <filesystem>
#include <map>
#include <numbers>
#include <optional>
#include <string>

namespace AE::PoseDrive {

/// Editor-only example inputs. These are not role anchors, rules, or a playback checkpoint.
struct InteractionTestSetup final {
    static constexpr float kMaximumDistance = 6.0F;
    static constexpr float kMaximumAngle = std::numbers::pi_v<float>;

    PlanarPose leader;
    float distance = 1.0F;
    float bearing = 0.0F;
    float facing = kMaximumAngle;
    std::map<std::string, double> graphNumbers;

    [[nodiscard]] PlanarPose PartnerPose() const noexcept;
    [[nodiscard]] bool operator==(const InteractionTestSetup&) const noexcept = default;
};

/// Editor data lives outside Content, keyed by the project's registered asset GUID (which survives a rename).
[[nodiscard]] std::filesystem::path InteractionTestSetupPath(const std::filesystem::path& contentRoot, std::uint64_t assetGuid);
[[nodiscard]] std::optional<InteractionTestSetup> LoadInteractionTestSetup(const std::filesystem::path& settingsPath);
/// Replaces only the editor settings file after a complete successful write; false leaves the old file intact.
[[nodiscard]] bool SaveInteractionTestSetup(const std::filesystem::path& settingsPath, const InteractionTestSetup& setup);

} // namespace AE::PoseDrive
