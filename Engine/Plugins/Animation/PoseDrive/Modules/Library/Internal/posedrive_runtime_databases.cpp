// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "posedrive_runtime_databases.h"

#include "ae_plugin.hpp"
#include "posedrive_document.h"
#include "posedrive_graph_node.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <map>
#include <mutex>
#include <set>
#include <system_error>
#include <vector>

namespace AE::PoseDrive {

namespace {

/// What a database was loaded from, to tell when it needs loading again: the built file, and the authored asset
/// beside it (its clips' requirements are read from there).
struct Stamp final {
    std::filesystem::file_time_type written{};
    std::uintmax_t size = 0U;
    std::filesystem::file_time_type assetWritten{};
    std::uintmax_t assetSize = 0U;
    bool operator==(const Stamp&) const noexcept = default;
};

struct State final {
    std::mutex mutex;
    /// By database id: the file it came from and what that file looked like.
    std::map<std::string, std::pair<std::filesystem::path, Stamp>> loaded;
    /// Files that could not be used, and what they looked like then: said once, not at every scan.
    std::map<std::filesystem::path, Stamp> refused;
    /// The same for the routers (typed `.asset` Pose Router), by router id.
    std::map<std::string, std::pair<std::filesystem::path, Stamp>> routersLoaded;
    std::map<std::filesystem::path, Stamp> routersRefused;
    /// The same for the traversal rule sets (typed `.asset` Traversal Rules), by rule set id.
    std::map<std::string, std::pair<std::filesystem::path, Stamp>> traversalsLoaded;
    std::map<std::filesystem::path, Stamp> traversalsRefused;
    /// The same for the environment profiles (typed `.asset` Environment Profile), by profile id.
    std::map<std::string, std::pair<std::filesystem::path, Stamp>> environmentsLoaded;
    std::map<std::filesystem::path, Stamp> environmentsRefused;
    /// The same for the interaction sets (typed `.asset` Interaction Set), by set id.
    std::map<std::string, std::pair<std::filesystem::path, Stamp>> interactionsLoaded;
    std::map<std::filesystem::path, Stamp> interactionsRefused;
    std::map<std::string, std::shared_ptr<const InteractionVariants>> versionedInteractions;
    /// Legacy Interaction assets, keyed by set ID and tracked by file stamp.
    std::map<std::string, std::pair<std::filesystem::path, Stamp>> legacyInteractionsLoaded;
    std::map<std::filesystem::path, Stamp> legacyInteractionsRefused;
    std::chrono::steady_clock::time_point lastScan{};
    bool scanned = false;
};

State& Shared() {
    static State state;
    return state;
}

bool StampOf(const std::filesystem::path& path, Stamp& out) {
    std::error_code error;
    out.written = std::filesystem::last_write_time(path, error);
    if (error) {
        return false;
    }
    out.size = std::filesystem::file_size(path, error);
    return !error;
}

void Warn(const std::filesystem::path& file, const std::string& why) {
    ae::Plugin::Log(AE_LOG_WARNING, "PoseDrive", "The database " + PathToUtf8(file.filename()) + " was not loaded: " + why);
}

/// Loads one database; false (and a warning, once per state of the file) when it cannot be used.
bool LoadOne(State& state, const std::filesystem::path& pddb, const std::string& databaseId, const Stamp& stamp,
             const PoseDatabaseFile& authored) {
    PoseDatabase database;
    const DatabaseResult read = PoseDatabase::Load(pddb, database);
    if (!read.IsOk()) {
        if (state.refused[pddb] != stamp) {
            Warn(pddb, read.message);
        }
        state.refused[pddb] = stamp;
        return false;
    }
    std::vector<LibraryClip> clips;
    for (const DatabaseClip& clip : database.Clips()) {
        const std::optional<AssetId> guid = ParseBuiltClipId(clip.id);
        if (!guid) {
            if (state.refused[pddb] != stamp) {
                Warn(pddb, "it was built without clip assets (\"" + clip.id + "\"); build it again in the editor.");
            }
            state.refused[pddb] = stamp;
            return false;
        }
        // A mirrored or time-warped copy plays the asset of the clip it was made from: it is bound once.
        if (std::ranges::any_of(clips, [&](const LibraryClip& c) { return c.clipId == clip.id; })) {
            continue;
        }
        LibraryClip bound{clip.id, *guid, {}};
        if (const auto rule = std::ranges::find_if(authored.clipRules, [&](const ClipRule& r) { return r.clip == *guid; });
            rule != authored.clipRules.end()) {
            bound.requirements = rule->requirements;
        }
        clips.push_back(std::move(bound));
    }
    std::vector<LibraryCategory> categories;
    for (const CategoryRule& category : authored.categories) {
        categories.push_back(LibraryCategory{category.id, category.text});
    }
    const std::shared_ptr<PoseDatabaseLibrary> library = LoadedDatabases();
    auto shared = std::make_shared<const PoseDatabase>(std::move(database));
    const LibraryResult result = library->Find(databaseId) != nullptr ? library->Replace(databaseId, shared, clips, categories)
                                                                      : library->Add(databaseId, shared, clips, categories);
    if (!result.IsOk()) {
        if (state.refused[pddb] != stamp) {
            Warn(pddb, result.message);
        }
        state.refused[pddb] = stamp;
        return false;
    }
    state.refused.erase(pddb);
    state.loaded[databaseId] = {pddb, stamp};
    return true;
}

/// Loads the project's routers the same way: by id, again only when the file changed, dropped when it went away.
void ScanRouters(State& state, const std::string& root) {
    std::set<std::string> present;
    for (const ae::ProjectFile& file : ae::ListFiles(".asset")) {
        const std::filesystem::path absolute = PathFromUtf8(root) / PathFromUtf8(file.path);
        Stamp stamp;
        if (!StampOf(absolute, stamp)) {
            continue;
        }
        const auto refused = state.routersRefused.find(absolute);
        if (refused != state.routersRefused.end() && refused->second == stamp) {
            continue;
        }
        const auto warn = [&](const std::string& why) {
            ae::Plugin::Log(AE_LOG_WARNING, "PoseDrive", "The router " + PathToUtf8(absolute.filename()) + " was not loaded: " + why);
            state.routersRefused[absolute] = stamp;
        };
        const std::optional<std::string> payload = ae::ReadAssetFile(PathToUtf8(absolute), AE_ASSET_KIND_POSE_ROUTER);
        if (!payload) {
            warn("it is not a pose router file.");
            continue;
        }
        Router router;
        if (const RouterResult parsed = ParseRouter(*payload, router); !parsed.IsValid()) {
            warn(parsed.field.empty() ? parsed.message : parsed.field + ": " + parsed.message);
            continue;
        }
        present.insert(router.id);
        const auto known = state.routersLoaded.find(router.id);
        if (known != state.routersLoaded.end() && known->second.first == absolute && known->second.second == stamp) {
            continue;
        }
        if (std::string problem = LoadedRouters()->Set(router); !problem.empty()) {
            warn(problem);
            continue;
        }
        state.routersRefused.erase(absolute);
        state.routersLoaded[router.id] = {absolute, stamp};
    }
    for (auto it = state.routersLoaded.begin(); it != state.routersLoaded.end();) {
        if (present.contains(it->first)) {
            ++it;
        } else {
            LoadedRouters()->Remove(it->first);
            it = state.routersLoaded.erase(it);
        }
    }
}

/// Loads the project's traversal rule sets the same way: by id, again only when the file changed, dropped when it went away.
void ScanTraversals(State& state, const std::string& root) {
    std::set<std::string> present;
    for (const ae::ProjectFile& file : ae::ListFiles(".asset")) {
        const std::filesystem::path absolute = PathFromUtf8(root) / PathFromUtf8(file.path);
        Stamp stamp;
        if (!StampOf(absolute, stamp)) {
            continue;
        }
        const auto refused = state.traversalsRefused.find(absolute);
        if (refused != state.traversalsRefused.end() && refused->second == stamp) {
            continue;
        }
        const auto warn = [&](const std::string& why) {
            ae::Plugin::Log(AE_LOG_WARNING, "PoseDrive", "The traversal rules " + PathToUtf8(absolute.filename()) + " were not loaded: " + why);
            state.traversalsRefused[absolute] = stamp;
        };
        const std::optional<std::string> payload = ae::ReadAssetFile(PathToUtf8(absolute), AE_ASSET_KIND_POSE_TRAVERSAL);
        if (!payload) {
            warn("it is not a traversal rules file.");
            continue;
        }
        TraversalRules rules;
        if (const TraversalResult parsed = ParseTraversalRules(*payload, rules); !parsed.IsValid()) {
            warn(parsed.field.empty() ? parsed.message : parsed.field + ": " + parsed.message);
            continue;
        }
        present.insert(rules.id);
        const auto known = state.traversalsLoaded.find(rules.id);
        if (known != state.traversalsLoaded.end() && known->second.first == absolute && known->second.second == stamp) {
            continue;
        }
        if (std::string problem = LoadedTraversals()->Set(rules); !problem.empty()) {
            warn(problem);
            continue;
        }
        state.traversalsRefused.erase(absolute);
        state.traversalsLoaded[rules.id] = {absolute, stamp};
    }
    for (auto it = state.traversalsLoaded.begin(); it != state.traversalsLoaded.end();) {
        if (present.contains(it->first)) {
            ++it;
        } else {
            LoadedTraversals()->Remove(it->first);
            it = state.traversalsLoaded.erase(it);
        }
    }
}

/// Loads the project's environment profiles the same way.
void ScanEnvironments(State& state, const std::string& root) {
    std::set<std::string> present;
    for (const ae::ProjectFile& file : ae::ListFiles(".asset")) {
        const std::filesystem::path absolute = PathFromUtf8(root) / PathFromUtf8(file.path);
        Stamp stamp;
        if (!StampOf(absolute, stamp)) {
            continue;
        }
        const auto refused = state.environmentsRefused.find(absolute);
        if (refused != state.environmentsRefused.end() && refused->second == stamp) {
            continue;
        }
        const auto warn = [&](const std::string& why) {
            ae::Plugin::Log(AE_LOG_WARNING, "PoseDrive", "The environment profile " + PathToUtf8(absolute.filename()) + " was not loaded: " + why);
            state.environmentsRefused[absolute] = stamp;
        };
        const std::optional<std::string> payload = ae::ReadAssetFile(PathToUtf8(absolute), AE_ASSET_KIND_POSE_ENVIRONMENT);
        if (!payload) {
            warn("it is not an environment profile file.");
            continue;
        }
        EnvironmentProfile profile;
        if (const EnvironmentResult parsed = ParseEnvironmentProfile(*payload, profile); !parsed.IsValid()) {
            warn(parsed.field.empty() ? parsed.message : parsed.field + ": " + parsed.message);
            continue;
        }
        present.insert(profile.id);
        const auto known = state.environmentsLoaded.find(profile.id);
        if (known != state.environmentsLoaded.end() && known->second.first == absolute && known->second.second == stamp) {
            continue;
        }
        if (std::string problem = LoadedEnvironments()->Set(profile); !problem.empty()) {
            warn(problem);
            continue;
        }
        state.environmentsRefused.erase(absolute);
        state.environmentsLoaded[profile.id] = {absolute, stamp};
    }
    for (auto it = state.environmentsLoaded.begin(); it != state.environmentsLoaded.end();) {
        if (present.contains(it->first)) {
            ++it;
        } else {
            LoadedEnvironments()->Remove(it->first);
            it = state.environmentsLoaded.erase(it);
        }
    }
}

/// Loads the project's interaction sets the same way.
void ScanInteractions(State& state, const std::string& root) {
    std::set<std::string> present;
    std::map<std::string, std::shared_ptr<const InteractionVariants>> versioned;
    auto files = ae::ListFiles(".asset");
    std::ranges::sort(files, {}, &ae::ProjectFile::path);
    for (const ae::ProjectFile& file : files) {
        const std::filesystem::path absolute = PathFromUtf8(root) / PathFromUtf8(file.path);
        Stamp stamp;
        if (!StampOf(absolute, stamp)) {
            continue;
        }
        const auto refused = state.interactionsRefused.find(absolute);
        if (refused != state.interactionsRefused.end() && refused->second == stamp) {
            continue;
        }
        const auto warn = [&](const std::string& why) {
            ae::Plugin::Log(AE_LOG_WARNING, "PoseDrive", "The interaction set " + PathToUtf8(absolute.filename()) + " was not loaded: " + why);
            state.interactionsRefused[absolute] = stamp;
        };
        const std::optional<std::string> payload = ae::ReadAssetFile(PathToUtf8(absolute), AE_ASSET_KIND_POSE_INTERACTION);
        if (!payload) {
            // .asset is shared by unrelated types; a refused typed read is expected for those files.
            continue;
        }
        InteractionSet set;
        if (!ParseInteractionSet(*payload, set).IsValid()) {
            InteractionVariants asset;
            const auto parsed = ParseInteractionVariants(*payload, asset);
            if (!parsed.IsValid()) {
                warn(parsed.field.empty() ? parsed.message : parsed.field + ": " + parsed.message);
                continue;
            }
            const std::string id = asset.id;
            if (!versioned.contains(id)) {
                versioned.emplace(id, std::make_shared<const InteractionVariants>(std::move(asset)));
            } else {
                // Select the first path on every scan, even after a file is removed.
                ae::Plugin::Log(AE_LOG_WARNING, "PoseDrive", "Duplicate Interaction asset id: " + id);
            }
            state.interactionsRefused.erase(absolute);
            continue;
        }
        present.insert(set.id);
        const auto known = state.interactionsLoaded.find(set.id);
        if (known != state.interactionsLoaded.end() && known->second.first == absolute && known->second.second == stamp) {
            continue;
        }
        if (std::string problem = LoadedInteractions()->Set(set); !problem.empty()) {
            warn(problem);
            continue;
        }
        state.interactionsRefused.erase(absolute);
        state.interactionsLoaded[set.id] = {absolute, stamp};
    }
    state.versionedInteractions = std::move(versioned);
    for (auto it = state.interactionsLoaded.begin(); it != state.interactionsLoaded.end();) {
        if (present.contains(it->first)) {
            ++it;
        } else {
            LoadedInteractions()->Remove(it->first);
            it = state.interactionsLoaded.erase(it);
        }
    }
}

/// Loads the project's legacy Interaction sets the same way.
void ScanLegacyInteractions(State& state, const std::string& root) {
    std::set<std::string> present;
    for (const ae::ProjectFile& file : ae::ListFiles(".asset")) {
        const std::filesystem::path absolute = PathFromUtf8(root) / PathFromUtf8(file.path);
        Stamp stamp;
        if (!StampOf(absolute, stamp)) {
            continue;
        }
        const auto refused = state.legacyInteractionsRefused.find(absolute);
        if (refused != state.legacyInteractionsRefused.end() && refused->second == stamp) {
            continue;
        }
        const auto warn = [&](const std::string& why) {
            ae::Plugin::Log(AE_LOG_WARNING, "PoseDrive", "The legacy Interaction set " + PathToUtf8(absolute.filename()) + " was not loaded: " + why);
            state.legacyInteractionsRefused[absolute] = stamp;
        };
        const std::optional<std::string> payload = ae::ReadAssetFile(PathToUtf8(absolute), AE_ASSET_KIND_POSE_TAKEDOWN);
        if (!payload) {
            warn("it is not a legacy Interaction set file.");
            continue;
        }
        TakedownSet set;
        if (const InteractionResult parsed = ParseTakedownSet(*payload, set); !parsed.IsValid()) {
            warn(parsed.field.empty() ? parsed.message : parsed.field + ": " + parsed.message);
            continue;
        }
        present.insert(set.id);
        const auto known = state.legacyInteractionsLoaded.find(set.id);
        if (known != state.legacyInteractionsLoaded.end() && known->second.first == absolute && known->second.second == stamp) {
            continue;
        }
        if (std::string problem = LoadedLegacyInteractions()->Set(set); !problem.empty()) {
            warn(problem);
            continue;
        }
        state.legacyInteractionsRefused.erase(absolute);
        state.legacyInteractionsLoaded[set.id] = {absolute, stamp};
    }
    for (auto it = state.legacyInteractionsLoaded.begin(); it != state.legacyInteractionsLoaded.end();) {
        if (present.contains(it->first)) {
            ++it;
        } else {
            LoadedLegacyInteractions()->Remove(it->first);
            it = state.legacyInteractionsLoaded.erase(it);
        }
    }
}

std::size_t Scan(State& state) {
    state.scanned = true;
    state.lastScan = std::chrono::steady_clock::now();
    const std::string root = ae::ContentRoot();
    std::set<std::string> present;
    for (const ae::ProjectFile& file : ae::ListFiles(".asset")) {
        const std::filesystem::path absolute = PathFromUtf8(root) / PathFromUtf8(file.path);
        const std::optional<std::string> payload = ae::ReadAssetFile(PathToUtf8(absolute), kPoseDatabaseKind);
        PoseDatabaseFile asset;
        if (!payload || !ParsePoseDatabaseFile(*payload, asset)) {
            continue;
        }
        std::filesystem::path pddb = absolute;
        pddb.replace_extension(".pddb");
        Stamp stamp;
        if (!StampOf(pddb, stamp)) {
            continue; // not built yet
        }
        Stamp authoredStamp;
        if (StampOf(absolute, authoredStamp)) {
            stamp.assetWritten = authoredStamp.written;
            stamp.assetSize = authoredStamp.size;
        }
        present.insert(asset.databaseId);
        const auto known = state.loaded.find(asset.databaseId);
        if (known != state.loaded.end() && known->second.first == pddb && known->second.second == stamp) {
            continue;
        }
        const auto refused = state.refused.find(pddb);
        if (refused != state.refused.end() && refused->second == stamp) {
            continue;
        }
        static_cast<void>(LoadOne(state, pddb, asset.databaseId, stamp, asset));
    }
    // A database whose file is gone (or no longer names that id) is dropped.
    for (auto it = state.loaded.begin(); it != state.loaded.end();) {
        if (present.contains(it->first)) {
            ++it;
        } else {
            LoadedDatabases()->Remove(it->first);
            it = state.loaded.erase(it);
        }
    }
    ScanRouters(state, root);
    ScanTraversals(state, root);
    ScanEnvironments(state, root);
    ScanInteractions(state, root);
    ScanLegacyInteractions(state, root);
    return state.loaded.size();
}

} // namespace

std::size_t LoadProjectDatabases() {
    State& state = Shared();
    std::scoped_lock lock(state.mutex);
    return Scan(state);
}

void RefreshProjectDatabasesIfStale() {
    State& state = Shared();
    std::scoped_lock lock(state.mutex);
    if (!state.scanned || std::chrono::steady_clock::now() - state.lastScan >= std::chrono::seconds(1)) {
        static_cast<void>(Scan(state));
    }
}

bool LoadProjectDatabaseIfMissing(const std::string& databaseId) {
    if (LoadedDatabases()->Find(databaseId) != nullptr) {
        return true;
    }
    State& state = Shared();
    std::scoped_lock lock(state.mutex);
    if (state.scanned && std::chrono::steady_clock::now() - state.lastScan < std::chrono::seconds(1)) {
        return false;
    }
    static_cast<void>(Scan(state));
    return LoadedDatabases()->Find(databaseId) != nullptr;
}

std::shared_ptr<const InteractionVariants> FindProjectInteractionVariants(const std::string& id) {
    State& state = Shared();
    std::scoped_lock lock(state.mutex);
    const auto it = state.versionedInteractions.find(id);
    return it == state.versionedInteractions.end() ? nullptr : it->second;
}

std::vector<std::string> ProjectInteractionVariantAssetIds() {
    State& state = Shared();
    std::scoped_lock lock(state.mutex);
    std::vector<std::string> ids;
    ids.reserve(state.versionedInteractions.size());
    for (const auto& entry : state.versionedInteractions) {
        ids.push_back(entry.first);
    }
    return ids;
}

std::shared_ptr<const TakedownSet> FindProjectDirectedSet(const std::string& id) {
    const auto canonical = FindProjectInteractionVariants(id);
    return ResolveDirectedInteractionAsset(canonical.get(), canonical ? nullptr : LoadedLegacyInteractions()->Find(id));
}

std::vector<std::string> ProjectDirectedSetIds() {
    State& state = Shared();
    std::scoped_lock lock(state.mutex);
    std::vector<std::string> ids;
    for (const auto& [id, asset] : state.versionedInteractions) {
        if (std::ranges::any_of(asset->variants, [](const auto& variant) { return variant.directed.has_value(); })) {
            ids.push_back(id);
        }
    }
    for (const auto& legacy : LoadedLegacyInteractions()->All()) {
        if (!state.versionedInteractions.contains(legacy->id)) {
            ids.push_back(legacy->id);
        }
    }
    std::ranges::sort(ids);
    return ids;
}

void UnloadProjectDatabases() {
    State& state = Shared();
    std::scoped_lock lock(state.mutex);
    for (const auto& entry : state.loaded) {
        LoadedDatabases()->Remove(entry.first);
    }
    state.loaded.clear();
    state.refused.clear();
    for (const auto& entry : state.routersLoaded) {
        LoadedRouters()->Remove(entry.first);
    }
    state.routersLoaded.clear();
    state.routersRefused.clear();
    for (const auto& entry : state.traversalsLoaded) {
        LoadedTraversals()->Remove(entry.first);
    }
    state.traversalsLoaded.clear();
    state.traversalsRefused.clear();
    for (const auto& entry : state.environmentsLoaded) {
        LoadedEnvironments()->Remove(entry.first);
    }
    state.environmentsLoaded.clear();
    state.environmentsRefused.clear();
    for (const auto& entry : state.interactionsLoaded) {
        LoadedInteractions()->Remove(entry.first);
    }
    state.interactionsLoaded.clear();
    state.versionedInteractions.clear();
    state.interactionsRefused.clear();
    for (const auto& entry : state.legacyInteractionsLoaded) {
        LoadedLegacyInteractions()->Remove(entry.first);
    }
    state.legacyInteractionsLoaded.clear();
    state.legacyInteractionsRefused.clear();
    state.scanned = false;
}

} // namespace AE::PoseDrive
