// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "animation_graph_component.h"
#include "skeleton_3d.h"

namespace AE::Editor {

struct MotionRigQuickSetup final {
    std::vector<Scene::AnimationExternalParameter> values;
    std::string message;
};

// Read-only analysis of the selected rest skeleton. The editor applies the
// resulting settings to one node in one undoable action, not to the asset.
[[nodiscard]] MotionRigQuickSetup PlanMotionRigQuickSetup(
    const Scene::Skeleton3DComponent& source, std::string_view nodeType, bool rightArm);

} // namespace AE::Editor
