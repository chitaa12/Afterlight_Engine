// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include "posedrive_environment_profile.h"
#include "posedrive_interaction_library.h"
#include "posedrive_takedown_set.h"
#include "posedrive_library.h"
#include "posedrive_router.h"
#include "posedrive_traversal_library.h"

#include <memory>

namespace AE::PoseDrive {

/// The pose databases this plugin has loaded, which Pose Search nodes search.
[[nodiscard]] std::shared_ptr<PoseDatabaseLibrary> LoadedDatabases();

/// The pose routers this plugin has loaded, which Pose Search nodes with a `router` setting follow.
[[nodiscard]] std::shared_ptr<RouterLibrary> LoadedRouters();
/// The traversal rule sets the graph nodes look up by id.
[[nodiscard]] std::shared_ptr<TraversalLibrary> LoadedTraversals();

/// The environment profiles the graph nodes look up by id (`environment.profile`).
[[nodiscard]] std::shared_ptr<EnvironmentLibrary> LoadedEnvironments();

/// The interaction sets the project holds, by id (`.aeinteraction`).
[[nodiscard]] std::shared_ptr<InteractionLibrary> LoadedInteractions();

/// Legacy Interaction sets discovered in the project, by ID.
[[nodiscard]] std::shared_ptr<TakedownLibrary> LoadedLegacyInteractions();

/// Registers the "posedrive.pose_search" node type with the engine's graph service. False when the service is not
/// there or the type could not be registered.
[[nodiscard]] bool RegisterPoseSearchGraphNode();

} // namespace AE::PoseDrive
