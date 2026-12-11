// Copyright (c) 2026 Westward Studio. All Rights Reserved.

// Fixture for the editor's plugin services tests: an ABI 3 plugin that registers an asset type through
// "ae.assets.v1" and reports what it was asked through "ae.report.v1". Plain C ABI only.

#include "ae_assets.h"

#include <cstddef>
#include <string>

namespace {

struct ReportService {
    AeServiceHeader header;
    void (*note)(const char* what);
};

const ReportService* g_report = nullptr;
const AeAssetsService* g_assets = nullptr;
const AeHost* g_host = nullptr;

void Note(const char* what) {
    if (g_report != nullptr && g_report->note != nullptr) {
        g_report->note(what);
    }
}

const uint8_t kPayload[] = {'h', 'e', 'l', 'l', 'o'};

AeResult Create(void*, const char* path) {
    Note("create");
    Note(path);
    // The plugin writes its own type's file; any other file is not its to write.
    Note(g_assets->writeAssetFile(g_host, path, AE_ASSET_KIND_POSE_DATABASE, kPayload, sizeof(kPayload)) == AE_OK ? "write own: ok"
                                                                                                                    : "write own: failed");
    const std::string other = std::string(path) + ".other";
    Note(g_assets->writeAssetFile(g_host, other.c_str(), AE_ASSET_KIND_POSE_DATABASE, kPayload, sizeof(kPayload)) == AE_ERR_DENIED
             ? "write other: denied"
             : "write other: allowed");
    return AE_OK;
}

AeResult Open(void*, const char* path) {
    Note("open");
    Note(path);
    return AE_OK;
}

const char* const kCapabilities[] = {"ae.editor.assets"};

int32_t Initialize(const AeHost* host) {
    g_report = static_cast<const ReportService*>(host->getService(host, "ae.report.v1"));
    const auto* assets = static_cast<const AeAssetsService*>(host->getService(host, AE_SERVICE_ASSETS));
    if (assets == nullptr) {
        return 1;
    }
    g_assets = assets;
    g_host = host;
    AeAssetTypeDesc type{};
    // Simulate the descriptor shipped before the optional flags field.
    type.structSize = static_cast<uint32_t>(offsetof(AeAssetTypeDesc, flags));
    type.extension = ".asset";
    type.assetKind = AE_ASSET_KIND_POSE_DATABASE;
    type.label = "Test Asset";
    type.addGroup = "Tests";
    type.create = &Create;
    type.open = &Open;
    if (assets->registerAssetType(host, &type) != AE_OK) {
        return 2;
    }
    // The same extension again is refused as taken.
    Note(assets->registerAssetType(host, &type) == AE_ERR_BUSY ? "second register: busy" : "second register: accepted");
    type.extension = "no-dot";
    Note(assets->registerAssetType(host, &type) == AE_OK ? "bad extension: accepted" : "bad extension: refused");
    type.structSize = sizeof(type);
    type.extension = ".aetest";
    type.assetKind = 0U;
    type.label = "Legacy Test Asset";
    type.flags = AE_ASSET_TYPE_HIDE_FROM_ADD;
    return assets->registerAssetType(host, &type) == AE_OK ? 0 : 3;
}

void Shutdown(const AeHost*) {
    Note("shutdown");
}

const AePluginDescriptor kDescriptor{
    AE_PLUGIN_ABI_VERSION,
    static_cast<uint32_t>(sizeof(AePluginDescriptor)),
    "ae.test-assets",
    "Assets Fixture Plugin",
    1U,
    0U,
    0U,
    0U,
    AE_ENGINE_PROTOCOL_VERSION,
    kCapabilities,
    1U,
    &Initialize,
    &Shutdown,
};

} // namespace

extern "C" AE_PLUGIN_EXPORT const AePluginDescriptor* AeNativePluginEntry() {
    return &kDescriptor;
}
