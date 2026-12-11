// Copyright (c) 2026 Westward Studio. All Rights Reserved.

// Fixture for the runtime's plugin services tests: an ABI 3 plugin that reads the project through "ae.project.v1". The
// test says which asset file to read in "ae.report.v1"'s `argument`. Plain C ABI only.

#include "ae_project.h"

#include <string>

namespace {

struct ReportService {
    AeServiceHeader header;
    void (*note)(const char* what);
    const char* (*argument)();
};

const ReportService* g_report = nullptr;

void Note(const std::string& what) {
    if (g_report != nullptr && g_report->note != nullptr) {
        g_report->note(what.c_str());
    }
}

struct Found {
    std::string path;
    uint64_t guid = 0U;
};

const char* const kCapabilities[] = {"ae.project.read"};

int32_t Initialize(const AeHost* host) {
    g_report = static_cast<const ReportService*>(host->getService(host, "ae.report.v1"));
    const auto* project = static_cast<const AeProjectService*>(host->getService(host, AE_SERVICE_PROJECT));
    if (project == nullptr || g_report == nullptr || g_report->argument == nullptr) {
        return 1;
    }
    char root[512] = {};
    project->copyContentRoot(host, root, sizeof(root));
    Note(std::string("root ") + root);

    Found found;
    const uint32_t count = project->listFiles(
        host, ".aetest",
        [](void* user, const char* path, const uint64_t guid) {
            auto* out = static_cast<Found*>(user);
            out->path = path;
            out->guid = guid;
        },
        &found);
    Note("listed " + std::to_string(count) + " " + found.path + " guid=" + std::to_string(found.guid));

    Found libraryFound;
    const uint32_t libraryCount = project->listAssets(
        host, AE_ASSET_KIND_ANIMATION_LIBRARY,
        [](void* user, const char* path, const uint64_t guid) {
            auto* out = static_cast<Found*>(user);
            out->path = path;
            out->guid = guid;
        },
        &libraryFound);
    Note("typed libraries " + std::to_string(libraryCount) + " " + libraryFound.path +
         " guid=" + std::to_string(libraryFound.guid));

    Found clipFound;
    const uint32_t clipCount = project->listAssets(
        host, AE_ASSET_KIND_ANIMATION,
        [](void* user, const char* path, const uint64_t guid) {
            auto* out = static_cast<Found*>(user);
            out->path = path;
            out->guid = guid;
        },
        &clipFound);
    Note("typed clips " + std::to_string(clipCount) + " " + clipFound.path +
         " guid=" + std::to_string(clipFound.guid));

    char resolved[512] = {};
    const uint32_t needed = project->resolveGuid(host, found.guid, resolved, sizeof(resolved));
    Note(needed == 0U ? std::string("resolve: unknown") : std::string("resolved ") + resolved);
    Note(project->resolveGuid(host, 0U, resolved, sizeof(resolved)) == 0U ? "guid 0: unknown" : "guid 0: found");

    const char* const library = g_report->argument();
    uint8_t data[16] = {};
    const uint32_t size = project->readAssetFile(host, library, AE_ASSET_KIND_ANIMATION_LIBRARY, nullptr, 0U);
    const uint32_t got = project->readAssetFile(host, library, AE_ASSET_KIND_ANIMATION_LIBRARY, data, sizeof(data));
    Note("read " + std::to_string(size) + "/" + std::to_string(got) + " " + std::string(reinterpret_cast<const char*>(data), got));
    Note(project->readAssetFile(host, library, AE_ASSET_KIND_POSE_DATABASE, data, sizeof(data)) == 0U ? "wrong kind: nothing"
                                                                                                      : "wrong kind: got it");
    Note(project->readAssetFile(host, "/no/such/file.aeanimlib", AE_ASSET_KIND_ANIMATION_LIBRARY, data, sizeof(data)) == 0U
             ? "missing file: nothing"
             : "missing file: got it");
    return 0;
}

void Shutdown(const AeHost*) {}

const AePluginDescriptor kDescriptor{
    AE_PLUGIN_ABI_VERSION,
    static_cast<uint32_t>(sizeof(AePluginDescriptor)),
    "ae.test-project",
    "Project Fixture Plugin",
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
