// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#pragma once

#include <cstdint>

namespace ae::render {

/// A matching depth snapshot is an occlusion aid for editor gizmos, not the rendered scene.
/// Budget exports in rendered viewport frames, including when a stationary finger is held.
[[nodiscard]] constexpr bool ShouldExportHostDepth(bool hasUsableSnapshot, bool viewChanged,
                                                    bool pointerActive, std::uint64_t frame) noexcept {
    if (!hasUsableSnapshot) {
        return true; // Bootstrap/drain both asynchronous PBOs; also applies to resized targets.
    }
    const std::uint64_t period = viewChanged || pointerActive ? 8U : 32U;
    return frame % period == 0U;
}

} // namespace ae::render
