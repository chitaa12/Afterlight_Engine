// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "ae_assets.h"
#include "editor_asset_type_extension.h"
#include "native_plugin_host.h"
#include "plugin_services_editor.h"

#include <algorithm>
#include <filesystem>
#include <string>
#include <vector>

#include <gtest/gtest.h>

namespace AE::PluginServices::Tests {
namespace {

const std::filesystem::path kAssetsPluginPath{AE_TEST_PLUGIN_ASSETS_PATH};

struct ReportService final {
    AeServiceHeader header{sizeof(ReportService), 1U};
    void (*note)(const char* what) = nullptr;
};

std::vector<std::string>& Notes() {
    static std::vector<std::string> notes;
    return notes;
}

ReportService& Report() {
    static ReportService report{{sizeof(ReportService), 1U}, [](const char* what) { Notes().emplace_back(what); }};
    return report;
}

TEST(PluginAssetsService, APluginRegistersAnAssetTypeTheEditorListsAndRemovesOnUnload) {
    Notes().clear();
    Plugins::PluginServiceRegistry services;
    ASSERT_TRUE(services.Register("ae.report.v1", &Report()));
    ASSERT_TRUE(RegisterEditorPluginServices(services));
    EXPECT_FALSE(RegisterEditorPluginServices(services)) << "registered once";

    Plugins::NativePluginRegistry registry;
    Plugins::NativePluginHost host(registry, &services);
    const Plugins::NativePluginLoadResult loaded = host.Load(kAssetsPluginPath);
    ASSERT_TRUE(loaded.IsLoaded()) << loaded.message;
    EXPECT_EQ(Notes(), (std::vector<std::string>{"second register: busy", "bad extension: refused"}));

    const Editor::EditorAssetTypeExtension type = Editor::EditorAssetTypes().Find(".asset", AE_ASSET_KIND_POSE_DATABASE);
    EXPECT_EQ(type.label, "Test Asset");
    EXPECT_EQ(type.addGroup, "Tests");
    EXPECT_FALSE(type.hideFromAdd) << "old descriptor has no flags";
    const auto legacy = Editor::EditorAssetTypes().Find(".aetest");
    EXPECT_TRUE(legacy.hideFromAdd);
    EXPECT_EQ(legacy.label, "Legacy Test Asset");
    EXPECT_TRUE(std::ranges::none_of(Editor::EditorAssetTypes().ListCreatable(), [](const auto& entry) {
        return entry.extension == ".aetest";
    }));
    const auto legacyFile = std::filesystem::temp_directory_path() / "existing.aetest";
    Notes().clear();
    EXPECT_TRUE(legacy.open(legacyFile));
    EXPECT_EQ(Notes(), (std::vector<std::string>{"open", legacyFile.generic_string()}));

    Notes().clear();
    const std::filesystem::path directory = std::filesystem::temp_directory_path() / "ae_plugin_assets_test";
    std::filesystem::create_directories(directory);
    const std::string file = (directory / "new.asset").generic_string();
    EXPECT_TRUE(type.create(file));
    EXPECT_TRUE(type.open(file));
    EXPECT_EQ(Notes(), (std::vector<std::string>{"create", file, "write own: ok", "write other: denied", "open", file}));
    EXPECT_FALSE(std::filesystem::exists(file + ".other"));
    std::filesystem::remove_all(directory);

    Notes().clear();
    EXPECT_TRUE(host.Unload("ae.test-assets"));
    EXPECT_TRUE(Editor::EditorAssetTypes().Find(".aetest").extension.empty()) << "the type goes with the plugin";
    EXPECT_EQ(Notes(), (std::vector<std::string>{"shutdown"}));
    UnregisterEditorPluginServices(services);
}

} // namespace
} // namespace AE::PluginServices::Tests
