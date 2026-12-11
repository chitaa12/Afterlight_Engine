// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#pragma once

#include "editor_viewport_input.h"

#include <algorithm>
#include <cmath>
#include <optional>

namespace AE::Editor {

/// Direct orbit for a read-only 3D preview. Android maps one finger to left drag and
/// releases that button when a second finger takes over; the pinch uses the wheel.
class PreviewOrbitInput final {
public:
    [[nodiscard]] std::optional<Math::Vector2> Update(const EditorViewportInput& input,
                                                     const Math::Vector2& viewSize) noexcept {
        using Button = EditorViewportInput::Button;
        const auto left = Button::Left;
        if (!input.hovered || !input.IsDown(left) || input.IsDown(Button::Middle) ||
            input.IsDown(Button::Right)) {
            m_armed = m_dragging = false;
            return std::nullopt;
        }

        if (input.IsClicked(left)) {
            const auto press = input.pressPos[EditorViewportInput::Index(left)];
            const float x = press.x - input.imageOrigin.x;
            const float y = press.y - input.imageOrigin.y;
            m_armed = x >= 0.0F && y >= 0.0F && x < viewSize.x && y < viewSize.y;
            m_dragging = false;
            // Never interpret the cursor warp to a new touch as motion.
            return std::nullopt;
        }

        const float scale = std::isfinite(input.dpiScale) ? std::max(0.25F, input.dpiScale) : 1.0F;
        if (!m_armed || (!m_dragging && !input.IsDragging(left, (input.touchNavigation ? 6.0F : 3.0F) * scale))) {
            return std::nullopt;
        }
        auto delta = m_dragging ? input.mouseDelta : input.DragDelta(left);
        if (!std::isfinite(delta.x) || !std::isfinite(delta.y)) {
            return std::nullopt;
        }
        m_dragging = true;
        return Math::Vector2{delta.x / scale, delta.y / scale};
    }

private:
    bool m_armed = false;
    bool m_dragging = false;
};

} // namespace AE::Editor
