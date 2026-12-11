// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include <cstddef>

namespace AE::PoseDrive {

// A graph decision and a recorded rendered pose come from different recorders.
// Never infer the existence of one from the other.
struct TraceReviewLayout final {
    bool decisions = false;
    bool replay = false;
    bool paths = false;

    constexpr bool operator==(const TraceReviewLayout&) const = default;
    [[nodiscard]] constexpr bool CostsVisible() const { return decisions && !paths; }
    [[nodiscard]] constexpr bool HasHistory() const { return decisions || replay; }

    [[nodiscard]] static constexpr TraceReviewLayout For(bool hasDecision, bool hasPose,
                                                          bool canDrawPaths, bool pathMode) {
        return {hasDecision, hasPose, hasDecision && canDrawPaths && pathMode};
    }
};

// Keep an explicitly selected source when possible. Preselect a sole live node for a
// fresh session, but never silently select a replacement after reviewing a stopped take.
[[nodiscard]] inline constexpr int TraceSourceSelection(int survivingIndex, std::size_t count, bool hasCapture) {
    return !hasCapture && count == 1U && survivingIndex == 0 ? 1 : survivingIndex;
}

} // namespace AE::PoseDrive
