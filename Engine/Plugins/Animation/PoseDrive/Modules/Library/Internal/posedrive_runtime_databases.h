// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include "posedrive_interaction_variants.h"

#include <cstddef>
#include <memory>
#include <vector>
#include <string>

namespace AE::PoseDrive {

/// Puts the built databases of the project into `LoadedDatabases()`, where Pose Search nodes find them. A database is
/// an `.aeposedb` with the `.pddb` the editor built beside it; it is loaded under the id the `.aeposedb` names. A
/// database already loaded is replaced only when its `.pddb` changed on disk, so a call with nothing new costs a scan
/// of the project's file list. Databases of files that went away are dropped. Returns how many are loaded now.
std::size_t LoadProjectDatabases();

/// Try the shared discovery pass after startup (the host's project snapshot can be populated after plugin load).
/// Missing live graph assets can retry without scanning on every step or once per evaluating node.
void RefreshProjectDatabasesIfStale();

/// For a node that asked for `databaseId` and did not find it: the project is scanned again (the file list may not have
/// existed when the plugin loaded), but not more than once a second, so a node naming a database that does not exist
/// costs nothing. True when `databaseId` is loaded afterwards.
bool LoadProjectDatabaseIfMissing(const std::string& databaseId);

[[nodiscard]] std::shared_ptr<const InteractionVariants> FindProjectInteractionVariants(const std::string& id);
[[nodiscard]] std::vector<std::string> ProjectInteractionVariantAssetIds();
[[nodiscard]] std::shared_ptr<const TakedownSet> FindProjectDirectedSet(const std::string& id);
[[nodiscard]] std::vector<std::string> ProjectDirectedSetIds();

/// Drops everything this loader put into `LoadedDatabases()` (the plugin is unloading).
void UnloadProjectDatabases();

} // namespace AE::PoseDrive
