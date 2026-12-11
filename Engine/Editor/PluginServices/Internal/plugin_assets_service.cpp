// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "plugin_services_internal.h"

#include "ae_file_envelope.h"
#include "editor.h"
#include "editor_asset_type_extension.h"
#include "plugin_host_context.h"
#include "plugin_services_editor.h"

#include <cstddef>
#include <map>
#include <mutex>
#include <set>
#include <string>

namespace AE::PluginServices {

namespace {

std::string Utf8(const std::filesystem::path& path) {
    const std::u8string text = path.generic_u8string();
    return std::string(text.begin(), text.end());
}

std::filesystem::path FromUtf8(const char* text) {
    return std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(text)));
}

/// The extensions each plugin registered: the files it may write.
std::mutex g_ownedMutex;
std::map<const Plugins::PluginHostContext*, std::set<std::string>>& Owned() {
    static std::map<const Plugins::PluginHostContext*, std::set<std::string>> owned;
    return owned;
}

AeResult RegisterAssetType(const AeHost* host, const AeAssetTypeDesc* type) {
    Plugins::PluginHostContext* const context = Plugins::PluginHostContext::From(host);
    constexpr auto required = offsetof(AeAssetTypeDesc, assetKind) + sizeof(AeAssetTypeDesc::assetKind);
    if (context == nullptr || type == nullptr || type->structSize < required || type->extension == nullptr ||
        type->label == nullptr || type->create == nullptr || type->open == nullptr) {
        return AE_ERR_INVALID_ARGUMENT;
    }
    if (context->IsShuttingDown()) {
        return AE_ERR_SHUTTING_DOWN;
    }
    Editor::EditorAssetTypeExtension entry;
    entry.extension = type->extension;
    entry.assetKind = type->assetKind;
    entry.label = type->label;
    entry.addGroup = type->addGroup != nullptr ? type->addGroup : "";
    constexpr auto flagsEnd = offsetof(AeAssetTypeDesc, flags) + sizeof(AeAssetTypeDesc::flags);
    entry.hideFromAdd = type->structSize >= flagsEnd && (type->flags & AE_ASSET_TYPE_HIDE_FROM_ADD) != 0U;
    const auto create = type->create;
    const auto open = type->open;
    void* const user = type->user;
    entry.create = [create, user](const std::filesystem::path& path) { return create(user, Utf8(path).c_str()) == AE_OK; };
    entry.open = [open, user](const std::filesystem::path& path) { return open(user, Utf8(path).c_str()) == AE_OK; };
    const std::string extension = entry.extension;
    const std::uint32_t assetKind = entry.assetKind;
    const std::string ownedKey = extension + "#" + std::to_string(assetKind);
    if (!Editor::EditorAssetTypes().Register(std::move(entry))) {
        return Editor::EditorAssetTypes().Find(extension, assetKind).extension.empty() ? AE_ERR_INVALID_ARGUMENT : AE_ERR_BUSY;
    }
    // The type belongs to the plugin: it goes with it, before the library (and the callbacks in it) is unmapped.
    {
        std::lock_guard lock(g_ownedMutex);
        Owned()[context].insert(ownedKey);
    }
    context->OnUnload([context, extension, assetKind, ownedKey] {
        Editor::EditorAssetTypes().Unregister(extension, assetKind);
        std::lock_guard lock(g_ownedMutex);
        if (auto owned = Owned().find(context); owned != Owned().end()) { owned->second.erase(ownedKey); if (owned->second.empty()) Owned().erase(owned); }
    });
    return AE_OK;
}

AeResult WriteAssetFile(const AeHost* host, const char* absolutePath, const std::uint32_t kind, const std::uint8_t* data,
                        const std::uint32_t size) {
    Plugins::PluginHostContext* const context = Plugins::PluginHostContext::From(host);
    if (context == nullptr || absolutePath == nullptr || (data == nullptr && size > 0U) || size == 0U) {
        return AE_ERR_INVALID_ARGUMENT;
    }
    const std::filesystem::path path = FromUtf8(absolutePath);
    {
        std::lock_guard lock(g_ownedMutex);
        const auto owned = Owned().find(context);
        if (owned == Owned().end() || !owned->second.contains(path.extension().string() + "#" + std::to_string(kind))) {
            return AE_ERR_DENIED;
        }
    }
    if (!Asset::IsAeFilePayloadSizeValid(size)) {
        return AE_ERR_INVALID_ARGUMENT;
    }
    const auto* const bytes = reinterpret_cast<const std::byte*>(data);
    return Asset::WriteAeFile(path, static_cast<Asset::AssetKind>(kind), std::vector<std::byte>(bytes, bytes + size)) ? AE_OK
                                                                                                                      : AE_ERR_FAILED;
}

AeResult RegisterProjectAsset(const AeHost* host, const char* absolutePath, const std::uint32_t kind) {
    Plugins::PluginHostContext* const context = Plugins::PluginHostContext::From(host);
    Editor::Editor* const editor = BoundEditor();
    if (context == nullptr || absolutePath == nullptr) {
        return AE_ERR_INVALID_ARGUMENT;
    }
    if (editor == nullptr) {
        return AE_ERR_UNSUPPORTED;
    }
    if (context->IsShuttingDown()) {
        return AE_ERR_SHUTTING_DOWN;
    }
    const std::filesystem::path path = FromUtf8(absolutePath);
    if (!path.is_absolute()) {
        return AE_ERR_INVALID_ARGUMENT;
    }
    {
        std::lock_guard lock(g_ownedMutex);
        const auto owned = Owned().find(context);
        if (owned == Owned().end() || !owned->second.contains(path.extension().string() + "#" + std::to_string(kind))) {
            return AE_ERR_DENIED;
        }
    }
    return editor->RegisterExistingProjectAsset(path, kind) ? AE_OK : AE_ERR_FAILED;
}

const AeAssetsService kTable{
    {static_cast<std::uint32_t>(sizeof(AeAssetsService)), 2U},
    &RegisterAssetType,
    &WriteAssetFile,
    &RegisterProjectAsset,
};

} // namespace

const AeAssetsService* AssetsServiceTable() noexcept {
    return &kTable;
}

} // namespace AE::PluginServices
