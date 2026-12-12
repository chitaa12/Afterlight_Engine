// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#pragma once

#include "vector3.h"

#include <cstdint>
#include <optional>

namespace AE::Editor {

/// Current posed bone positions; distinct from the draggable requested target.
struct EditorMotionRigGuide final {
    Math::Vector3 shoulder;
    Math::Vector3 hand;
    std::optional<Math::Vector3> head;
    bool aiming = false;
};

struct EditorLookAtMarker final {
    std::uint32_t node = 0;
    Math::Vector3 bone;
    Math::Vector3 target;
    bool selected = false;
    bool fixed = true;
    bool drawTarget = true;
};

} // namespace AE::Editor
