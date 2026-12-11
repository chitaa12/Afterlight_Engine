// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "ae_file_envelope.h"
#include "ae_project.h"
#include "asset_database.h"
#include "native_plugin_host.h"
#include "plugin_services_runtime.h"
#include "project_file_index.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

namespace AE::PluginRuntime::Tests {
namespace {

const std::filesystem::path kProjectPluginPath{AE_TEST_PLUGIN_PROJECT_PATH};

struct ReportService final {
    AeServiceHeader header{sizeof(ReportService), 1U};
    void (*note)(const char* what) = nullptr;
    const char* (*argument)() = nullptr;
};

std::vector<std::string>& Notes() {
    static std::vector<std::string> notes;
    return notes;
}

std::string& Argument() {
    static std::string argument;
    return argument;
}

ReportService& Report() {
    static ReportService report{{sizeof(ReportService), 1U}, [](const char* what) { Notes().emplace_back(what); },
                                []() -> const char* { return Argument().c_str(); }};
    return report;
}

bool WriteText(const std::filesystem::path& path, const std::string& text) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream file(path, std::ios::binary);
    file << text;
    return file.good();
}

TEST(PluginProjectService, APluginListsTheProjectsFilesResolvesGuidsAndReadsAssetFiles) {
    Notes().clear();
    const std::filesystem::path root = std::filesystem::temp_directory_path() / "ae_plugin_project_test";
    std::filesystem::remove_all(root);
    ASSERT_TRUE(WriteText(root / "Things" / "one.aetest", "one"));
    ASSERT_TRUE(WriteText(root / "other.txt", "other"));
    const std::filesystem::path library = root / "Animations" / "walk.asset";
    const std::filesystem::path clip = root / "Animations" / "walk_clip.acast";
    const std::filesystem::path unrelated = root / "Animations" / "character.asset";
    std::filesystem::create_directories(library.parent_path());
    const std::string payload = "hello";
    const std::vector<std::byte> payloadBytes(
        reinterpret_cast<const std::byte*>(payload.data()),
        reinterpret_cast<const std::byte*>(payload.data()) + payload.size());
    ASSERT_TRUE(Asset::WriteAeFile(library, Asset::AssetKind::AnimationLibrary, payloadBytes));
    ASSERT_TRUE(Asset::WriteAeFile(clip, Asset::AssetKind::Animation, payloadBytes));
    ASSERT_TRUE(Asset::WriteAeFile(unrelated, Asset::AssetKind::Prefab, payloadBytes));

    Asset::AssetDatabase database;
    const Asset::AssetGuid guid = database.Register(root / "Things" / "one.aetest");
    const Asset::AssetGuid libraryGuid = database.Register(library);
    const Asset::AssetGuid clipGuid = database.Register(clip);
    ASSERT_NE(database.Register(unrelated).value, 0U);
    ASSERT_NE(guid.value, 0U);
    ASSERT_NE(libraryGuid.value, 0U);
    ASSERT_NE(clipGuid.value, 0U);
    Asset::ProjectFileIndex index(root);
    EXPECT_EQ(index.GetRefreshGeneration(), 0U); // Standalone startup has no editor tick.

    Argument() = library.generic_string();
    Plugins::PluginServiceRegistry services;
    ASSERT_TRUE(services.Register("ae.report.v1", &Report()));
    ASSERT_TRUE(RegisterRuntimePluginServices(services));
    EXPECT_FALSE(RegisterRuntimePluginServices(services)) << "registered once";
    BindProject(&index, &database);

    Plugins::NativePluginRegistry registry;
    Plugins::NativePluginHost host(registry, &services);
    const Plugins::NativePluginLoadResult loaded = host.Load(kProjectPluginPath);
    ASSERT_TRUE(loaded.IsLoaded()) << loaded.message;
    EXPECT_EQ(index.GetRefreshGeneration(), 1U) << "only the first enumeration primes the snapshot";

    const auto noted = [](const std::string& line) { return std::ranges::find(Notes(), line) != Notes().end(); };
    EXPECT_TRUE(noted("root " + index.GetSnapshot().contentRoot.generic_string()));
    EXPECT_TRUE(noted("listed 1 Things/one.aetest guid=" + std::to_string(guid.value)));
    EXPECT_TRUE(noted("typed libraries 1 Animations/walk.asset guid=" + std::to_string(libraryGuid.value)));
    EXPECT_TRUE(noted("typed clips 1 Animations/walk_clip.acast guid=" + std::to_string(clipGuid.value)));
    EXPECT_TRUE(noted("resolved " + database.Resolve(guid).generic_string()));
    EXPECT_TRUE(noted("guid 0: unknown"));
    EXPECT_TRUE(noted("read 5/5 hello"));
    EXPECT_TRUE(noted("wrong kind: nothing"));
    EXPECT_TRUE(noted("missing file: nothing"));

    EXPECT_TRUE(host.Unload("ae.test-project"));
    UnbindProject(&index);
    UnregisterRuntimePluginServices(services);
    std::filesystem::remove_all(root);
}

TEST(PluginProjectService, TypedFirstEnumerationPrimesOnlyOnceAndKeepsExplicitRefresh) {
    const auto root = std::filesystem::temp_directory_path() / "ae_plugin_project_typed_first";
    std::filesystem::remove_all(root);
    ASSERT_TRUE(WriteText(root / "initial.txt", "initial"));
    Asset::AssetDatabase database;
    Asset::ProjectFileIndex index(root);
    Plugins::PluginServiceRegistry services;
    ASSERT_TRUE(RegisterRuntimePluginServices(services));
    const auto* table = static_cast<const AeProjectService*>(services.Find(AE_SERVICE_PROJECT).table);
    ASSERT_NE(table, nullptr);
    BindProject(&index, &database);
    char rootText[1024]{};
    EXPECT_GT(table->copyContentRoot(nullptr, rootText, sizeof(rootText)), 0U);
    EXPECT_EQ(index.GetRefreshGeneration(), 0U) << "root lookup itself should not scan";
    const auto visitor = [](void*, const char*, std::uint64_t) {};
    EXPECT_EQ(table->listAssets(nullptr, AE_ASSET_KIND_ANIMATION_LIBRARY, visitor, nullptr), 0U);
    EXPECT_EQ(index.GetRefreshGeneration(), 1U);
    EXPECT_TRUE(WriteText(root / "later.txt", "later"));
    EXPECT_EQ(table->listFiles(nullptr, ".txt", visitor, nullptr), 1U);
    EXPECT_EQ(index.GetRefreshGeneration(), 1U);
    EXPECT_TRUE(index.Refresh(database));
    EXPECT_EQ(table->listFiles(nullptr, ".txt", visitor, nullptr), 2U);
    EXPECT_EQ(index.GetRefreshGeneration(), 2U);
    UnbindProject(&index);
    UnregisterRuntimePluginServices(services);
    std::filesystem::remove_all(root);
}

TEST(PluginProjectService, TypedReadSkipsUnrelatedLooseAssetsAndKeepsBoundedCopy) {
    const auto root = std::filesystem::temp_directory_path() / "ae_plugin_project_typed_payload";
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root);
    const auto mesh = root / "mesh.asset";
    const auto router = root / "router.asset";
    const auto bad = root / "broken.asset";
    const std::vector<std::byte> payload(8U, std::byte{42});
    ASSERT_TRUE(Asset::WriteAeFile(mesh, Asset::AssetKind::Mesh, payload));
    ASSERT_TRUE(Asset::WriteAeFile(router, Asset::AssetKind::PoseRouter, payload));
    ASSERT_TRUE(WriteText(bad, "not an asset header"));

    Plugins::PluginServiceRegistry services;
    ASSERT_TRUE(RegisterRuntimePluginServices(services));
    const auto* table = static_cast<const AeProjectService*>(services.Find(AE_SERVICE_PROJECT).table);
    ASSERT_NE(table, nullptr);

    // Loose files need not be indexed or registered for the runtime's direct typed read.
    std::uint8_t buffer[] = {0x65U, 0x66U};
    EXPECT_EQ(table->readAssetFile(nullptr, mesh.generic_string().c_str(), AE_ASSET_KIND_POSE_ROUTER, buffer, 1U), 0U);
    EXPECT_EQ(table->readAssetFile(nullptr, bad.generic_string().c_str(), AE_ASSET_KIND_POSE_ROUTER, buffer, 1U), 0U);
    EXPECT_EQ(buffer[0], 0x65U);
    EXPECT_EQ(table->readAssetFile(nullptr, router.generic_string().c_str(), AE_ASSET_KIND_POSE_ROUTER, nullptr, 0U), 8U);
    EXPECT_EQ(table->readAssetFile(nullptr, router.generic_string().c_str(), AE_ASSET_KIND_POSE_ROUTER, buffer, 1U), 8U);
    EXPECT_EQ(buffer[0], 42U);
    EXPECT_EQ(buffer[1], 0x66U);

    UnregisterRuntimePluginServices(services);
    std::filesystem::remove_all(root);
}

TEST(PluginProjectService, WithoutAProjectTheQueriesAnswerNothing) {
    BindProject(nullptr, nullptr);
    Plugins::PluginServiceRegistry services;
    ASSERT_TRUE(RegisterRuntimePluginServices(services));
    const Plugins::PluginServiceEntry entry = services.Find(AE_SERVICE_PROJECT);
    ASSERT_NE(entry.table, nullptr);
    EXPECT_EQ(entry.requiredCapability, AE_CAPABILITY_PROJECT_READ);
    const auto* table = static_cast<const AeProjectService*>(entry.table);
    char buffer[16];
    EXPECT_EQ(table->copyContentRoot(nullptr, buffer, sizeof(buffer)), 0U);
    EXPECT_EQ(table->resolveGuid(nullptr, 5U, buffer, sizeof(buffer)), 0U);
    EXPECT_EQ(table->listFiles(nullptr, ".aeanim", nullptr, nullptr), 0U);
    ASSERT_EQ(table->header.version, 2U);
    ASSERT_NE(table->listAssets, nullptr);
    EXPECT_EQ(table->listAssets(nullptr, AE_ASSET_KIND_ANIMATION_LIBRARY, nullptr, nullptr), 0U);
    UnregisterRuntimePluginServices(services);
}

} // namespace
} // namespace AE::PluginRuntime::Tests
