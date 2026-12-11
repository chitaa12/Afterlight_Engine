// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "plugin_runtime_internal.h"

#include "ae_file_envelope.h"
#include "asset_type_registry.h"
#include "i_asset_database.h"
#include "i_project_file_index.h"
#include "plugin_services_runtime.h"

#include <algorithm>
#include <cstring>
#include <mutex>
#include <optional>
#include <string>

namespace AE::PluginRuntime {

namespace {

struct Bound final {
    Asset::IProjectFileIndex* index = nullptr;
    const Asset::IAssetDatabase* database = nullptr;
    bool initializedByEnumeration = false;
};

std::mutex g_mutex;
Bound g_bound;

Bound Current() {
    std::scoped_lock lock(g_mutex);
    return g_bound;
}

std::optional<Asset::ProjectFileSnapshot> EnumerationSnapshot() {
    std::scoped_lock lock(g_mutex);
    if (g_bound.index == nullptr) {
        return std::nullopt;
    }
    // The editor normally refreshes its project snapshot. Standalone (including Android) does not
    // have an editor tick: let the first explicit enumeration take one read-only snapshot if needed.
    // A failed walk is not retried on every SDK query; an editor can still refresh it independently.
    if (!g_bound.initializedByEnumeration && g_bound.database != nullptr) {
        g_bound.initializedByEnumeration = true;
        if (g_bound.index->GetRefreshGeneration() == 0U) {
            static_cast<void>(g_bound.index->Refresh(*g_bound.database));
        }
    }
    return g_bound.index->GetSnapshot();
}

/// Copies `text` to `buffer` (NUL-terminated, cut to `capacity`); the size it needs, NUL included.
std::uint32_t CopyOut(const std::string& text, char* buffer, const std::uint32_t capacity) {
    const std::uint32_t needed = static_cast<std::uint32_t>(text.size() + 1U);
    if (buffer != nullptr && capacity > 0U) {
        const std::uint32_t count = std::min<std::uint32_t>(capacity - 1U, static_cast<std::uint32_t>(text.size()));
        std::memcpy(buffer, text.data(), count);
        buffer[count] = '\0';
    }
    return needed;
}

std::string Utf8(const std::filesystem::path& path) {
    const std::u8string text = path.generic_u8string();
    return std::string(text.begin(), text.end());
}

std::filesystem::path FromUtf8(const char* text) {
    return std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(text)));
}

std::uint32_t CopyContentRoot(const AeHost*, char* buffer, const std::uint32_t capacity) {
    const Bound bound = Current();
    if (bound.index == nullptr) {
        return 0U;
    }
    const std::filesystem::path root = bound.index->GetSnapshot().contentRoot;
    return root.empty() ? 0U : CopyOut(Utf8(root), buffer, capacity);
}

std::uint32_t ListFiles(const AeHost*, const char* extension, AeProjectFileFn callback, void* user) {
    if (callback == nullptr) {
        return 0U;
    }
    const auto snapshot = EnumerationSnapshot();
    if (!snapshot) {
        return 0U;
    }
    std::uint32_t count = 0U;
    for (const Asset::ProjectFileEntry& entry : snapshot->entries) {
        if (entry.kind != Asset::ProjectFileEntryKind::File) {
            continue;
        }
        if (extension != nullptr && entry.relativePath.extension() != extension) {
            continue;
        }
        callback(user, Utf8(entry.relativePath).c_str(), entry.registeredAssetGuid.has_value() ? entry.registeredAssetGuid->value : 0U);
        ++count;
    }
    return count;
}

std::uint32_t ResolveGuid(const AeHost*, const std::uint64_t guid, char* buffer, const std::uint32_t capacity) {
    const Bound bound = Current();
    if (bound.database == nullptr || guid == 0U) {
        return 0U;
    }
    const std::filesystem::path path = bound.database->Resolve(Asset::AssetGuid{guid});
    return path.empty() ? 0U : CopyOut(Utf8(path), buffer, capacity);
}

std::uint32_t ListAssets(const AeHost*, const std::uint32_t kind, AeProjectFileFn callback, void* user) {
    if (callback == nullptr) {
        return 0U;
    }
    const auto snapshot = EnumerationSnapshot();
    if (!snapshot) {
        return 0U;
    }
    std::uint32_t count = 0U;
    for (const Asset::ProjectFileEntry& entry : snapshot->entries) {
        if (entry.kind != Asset::ProjectFileEntryKind::File || !entry.registeredAssetGuid.has_value() ||
            !Asset::IsCookableNativeEnvelopeExtension(entry.relativePath.extension().string())) {
            continue;
        }
        const std::optional<Asset::AeFileHeader> header =
            Asset::ReadAeFileHeader(snapshot->contentRoot / entry.relativePath);
        if (!header.has_value() || static_cast<std::uint32_t>(header->assetType) != kind) {
            continue;
        }
        const std::string relative = Utf8(entry.relativePath);
        callback(user, relative.c_str(), entry.registeredAssetGuid->value);
        ++count;
    }
    return count;
}

std::uint32_t ReadAssetFile(const AeHost*, const char* absolutePath, const std::uint32_t kind, std::uint8_t* data,
                            const std::uint32_t capacity) {
    if (absolutePath == nullptr) {
        return 0U;
    }
    const auto path = FromUtf8(absolutePath);
    // A typed lookup on the generic .asset extension is often a deliberate negative.
    // Reject by header before allocating or reading a potentially large unrelated asset.
    const auto header = Asset::ReadAeFileHeader(path);
    if (!header.has_value() || static_cast<std::uint32_t>(header->assetType) != kind) {
        return 0U;
    }
    const auto file = Asset::ReadAeFile(path);
    if (!file.has_value() || static_cast<std::uint32_t>(file->first.assetType) != kind || file->second.empty() ||
        file->second.size() > 0xFFFFFFFFU) {
        return 0U;
    }
    if (data != nullptr) {
        std::memcpy(data, file->second.data(), std::min<std::size_t>(capacity, file->second.size()));
    }
    return static_cast<std::uint32_t>(file->second.size());
}

const AeProjectService kTable{
    {static_cast<std::uint32_t>(sizeof(AeProjectService)), 2U},
    &CopyContentRoot,
    &ListFiles,
    &ResolveGuid,
    &ReadAssetFile,
    &ListAssets,
};

} // namespace

const AeProjectService* ProjectServiceTable() noexcept {
    return &kTable;
}

void BindProject(Asset::IProjectFileIndex* index, const Asset::IAssetDatabase* database) {
    std::scoped_lock lock(g_mutex);
    g_bound = Bound{index, database};
}

void UnbindProject(const Asset::IProjectFileIndex* index) {
    std::scoped_lock lock(g_mutex);
    if (g_bound.index == index) {
        g_bound = Bound{};
    }
}

} // namespace AE::PluginRuntime
