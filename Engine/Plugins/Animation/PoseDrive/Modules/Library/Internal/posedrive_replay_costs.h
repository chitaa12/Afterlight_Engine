// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#pragma once

#include "posedrive_pose_search_node.h"

#include <cmath>
#include <cstdio>
#include <optional>
#include <string>

namespace AE::PoseDrive {

[[nodiscard]] inline std::optional<float> CapturedReplayCost(const float cost) {
    return std::isfinite(cost) && cost >= 0.0F ? std::optional<float>{cost} : std::nullopt;
}

[[nodiscard]] inline bool SameCapturedReplayRow(const PoseSearchTraceRow& a, const PoseSearchTraceRow& b) {
    return a.row >= 0 && a.clip != 0U && a.row == b.row && a.clip == b.clip;
}

/// The trace only records two scored rows. Do not assign either score to a different selected pose.
[[nodiscard]] inline std::optional<float> SelectedReplayCost(const PoseSearchTraceFrame& frame) {
    const auto current = SameCapturedReplayRow(frame.selected, frame.continuing)
        ? CapturedReplayCost(frame.continuingCost) : std::nullopt;
    const auto candidate = SameCapturedReplayRow(frame.selected, frame.candidate)
        ? CapturedReplayCost(frame.candidateCost) : std::nullopt;
    if (current && candidate && *current != *candidate) return std::nullopt;
    return current ? current : candidate;
}

/// Best candidate minus the continuing pose. Negative favors the candidate; missing is not a zero cost.
[[nodiscard]] inline std::optional<float> ReplayCostDelta(const float best, const float current) {
    if (!CapturedReplayCost(best) || !CapturedReplayCost(current)) return std::nullopt;
    return best - current;
}

/// Short, nonzero-preserving text for a narrow comparison column. The selected row exposes more precision.
[[nodiscard]] inline std::string CompactReplayNumber(const std::optional<float> value, const bool signedDelta = false) {
    if (!value || !std::isfinite(*value)) return "—";
    if (*value == 0.0F) return "0";
    const float magnitude = std::abs(*value);
    const bool exponential = magnitude < 0.01F || magnitude >= 1000.0F;
    // Avoid rounding 999.x up into a long exponent at three significant digits.
    char result[32];
    std::snprintf(result, sizeof(result), exponential ? (signedDelta ? "%+.0e" : "%.0e")
        : (signedDelta ? "%+.2g" : "%.2g"), static_cast<double>(*value));
    std::string text(result);
    if (const auto exponent = text.find('e'); exponent != std::string::npos) {
        auto digits = exponent + 1U;
        if (text[digits] == '+') text.erase(digits, 1U);
        else if (text[digits] == '-') ++digits;
        while (digits + 1U < text.size() && text[digits] == '0') text.erase(digits, 1U);
    }
    return text;
}

/// Preserve normal precision where it fits, but keep extreme totals readable in the Scores table.
[[nodiscard]] inline std::string ReplayScoreText(const std::optional<float> value, const bool narrow = false) {
    if (!value || !CapturedReplayCost(*value)) return "—";
    char result[32];
    std::snprintf(result, sizeof(result), "%.5g", static_cast<double>(*value));
    const std::string precise(result);
    return narrow && precise.size() > 6U ? CompactReplayNumber(value) : precise;
}

struct ReplayChannelGap final {
    std::size_t channelIndex;
    float delta;
};

[[nodiscard]] inline std::optional<ReplayChannelGap> LargestReplayChannelGap(const PoseSearchTraceFrame& frame) {
    std::optional<ReplayChannelGap> result;
    for (std::size_t i = 0U; i < frame.channelCosts.size(); ++i) {
        const auto& cost = frame.channelCosts[i];
        const auto delta = ReplayCostDelta(cost.candidate, cost.continuing);
        if (delta && *delta != 0.0F && (!result || std::abs(*delta) > std::abs(result->delta))) {
            result = ReplayChannelGap{i, *delta};
        }
    }
    return result;
}

} // namespace AE::PoseDrive
