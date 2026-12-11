// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include <string>
#include <string_view>

namespace AE::PoseDrive {

/// The asset type PoseDrive registers.
inline constexpr std::string_view kPoseDatabaseExtension = ".asset";
/// The Pose Router asset type.
inline constexpr std::string_view kPoseRouterExtension = ".asset";
/// The Traversal Rules asset type.
inline constexpr std::string_view kPoseTraversalExtension = ".asset";
/// File extension used by the legacy Interaction asset type.
inline constexpr std::string_view kLegacyInteractionExtension = ".asset";

/// The Interaction asset type.
inline constexpr std::string_view kPoseInteractionExtension = ".asset";
/// The Environment Profile asset type.
inline constexpr std::string_view kPoseEnvironmentExtension = ".asset";

/// Adds PoseDrive to the editor through the plugin SDK's services: the Pose Database and Pose Router asset types (the + Add menu
/// entries under Animation, Open), its windows, and what it adds to an Entity Editor. False when the editor has no asset
/// service to register with (a game, a build without an editor).
[[nodiscard]] bool RegisterEditor();

/// Closes what is open and lets go of the editor's parts. Before the library unloads.
void ShutdownEditor();

/// The file beside an entity asset that names its Pose Database (one line, the database's path from the content root).
[[nodiscard]] std::string EntityDatabaseLinkPath(const std::string& entityAsset);
/// The linked database's path as stored (empty when there is no link).
[[nodiscard]] std::string ReadEntityDatabaseLink(const std::string& entityAsset);
/// Writes the link; an empty `relative` removes it. False when the file could not be written.
bool WriteEntityDatabaseLink(const std::string& entityAsset, const std::string& relative);

/// The same for the entity's Pose Router (`<entity>.poserouter`).
[[nodiscard]] std::string ReadEntityRouterLink(const std::string& entityAsset);
bool WriteEntityRouterLink(const std::string& entityAsset, const std::string& relative);

} // namespace AE::PoseDrive
