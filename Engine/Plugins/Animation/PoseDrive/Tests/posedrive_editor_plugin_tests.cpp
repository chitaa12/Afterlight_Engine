// Copyright (c) 2026 Westward Studio. All Rights Reserved.

// The editor's part of PoseDrive, through the real library: loaded with the editor's plugin services it registers the
// Pose Database asset type, creates a valid file, and takes everything away again when it unloads.

#include "ae_file_envelope.h"
#include "prism/Menu.h"

#include <algorithm>
#include "editor_asset_type_extension.h"
#include "native_plugin_host.h"
#include "plugin_services_editor.h"
#include "plugin_services_runtime.h"
#include "posedrive_document.h"
#include "posedrive_interaction_document.h"
#include "posedrive_takedown_document.h"

#include <filesystem>
#include <string>

#include <gtest/gtest.h>

#include "Support/test_scratch.h"

namespace AE::PoseDrive {
namespace {

TEST(PoseDriveEditorPlugin, TheLibraryAddsThePoseDatabaseToTheEditorAndRemovesItOnUnload) {
    Plugins::PluginServiceRegistry services;
    ASSERT_TRUE(PluginRuntime::RegisterRuntimePluginServices(services));
    ASSERT_TRUE(PluginServices::RegisterEditorPluginServices(services));
    Plugins::NativePluginRegistry registry;
    Plugins::NativePluginHost host(registry, &services);
    const Plugins::NativePluginLoadResult loaded = host.Load(std::filesystem::path{AE_POSEDRIVE_LIBRARY_PATH});
    ASSERT_TRUE(loaded.IsLoaded()) << loaded.message;

    const auto hasSearchLauncher = [] {
        std::vector<prism::MenuItem> items;
        prism::MenuExtensions::global().merge("Window", items);
        return std::any_of(items.begin(), items.end(), [](const auto& i) {
            return i.label == "Pose Search..." && i.enabled && static_cast<bool>(i.action);
        });
    };
    EXPECT_TRUE(hasSearchLauncher());

    const Editor::EditorAssetTypeExtension type = Editor::EditorAssetTypes().Find(".asset", kPoseDatabaseKind);
    EXPECT_EQ(type.label, "Pose Database");
    EXPECT_EQ(type.addGroup, "Animation");
    const Editor::EditorAssetTypeExtension schemaType = Editor::EditorAssetTypes().Find(".asset", kPoseSchemaKind);
    EXPECT_EQ(schemaType.label, "Pose Schema");
    EXPECT_EQ(schemaType.addGroup, "Animation");

    const std::filesystem::path directory = ::AE::Tests::ScratchRoot() / "posedrive_editor_plugin";
    std::filesystem::remove_all(directory);
    std::filesystem::create_directories(directory);
    const std::filesystem::path file = directory / "Locomotion.asset";
    ASSERT_TRUE(type.create(file.generic_string()));
    const std::filesystem::path schemaFile = directory / "Humanoid.asset";
    ASSERT_TRUE(schemaType.create(schemaFile.generic_string()));
    const auto schemaEnvelope = Asset::ReadAeFile(schemaFile);
    ASSERT_TRUE(schemaEnvelope.has_value());
    EXPECT_EQ(schemaEnvelope->first.assetType, Asset::AssetKind::PoseSchema);
    PoseSchema standalone;
    ASSERT_TRUE(ParsePoseSchemaAsset(std::string(reinterpret_cast<const char*>(schemaEnvelope->second.data()),
                                                  schemaEnvelope->second.size()), standalone));
    EXPECT_EQ(standalone, Api::MakeStarterSchema());

    // What the plugin wrote is a Pose Database the engine itself reads, with the starter schema.
    const auto envelope = Asset::ReadAeFile(file);
    ASSERT_TRUE(envelope.has_value());
    EXPECT_EQ(envelope->first.assetType, Asset::AssetKind::PoseDatabase);
    PoseDatabaseFile content;
    ASSERT_TRUE(ParsePoseDatabaseFile(std::string(reinterpret_cast<const char*>(envelope->second.data()), envelope->second.size()), content));
    EXPECT_EQ(content.databaseId, "Locomotion");
    EXPECT_EQ(content.animationLibrary, 0U);
    PoseSchema schema;
    ASSERT_TRUE(ParsePoseSchema(content.schemaJson, schema).IsValid());
    EXPECT_EQ(schema, Api::MakeStarterSchema());

    EXPECT_TRUE(host.Unload("ae.posedrive"));
    EXPECT_FALSE(hasSearchLauncher());
    EXPECT_TRUE(Editor::EditorAssetTypes().Find(".asset", kPoseDatabaseKind).extension.empty()) << "the type goes with the plugin";
    EXPECT_TRUE(Editor::EditorAssetTypes().Find(".asset", kPoseSchemaKind).extension.empty()) << "the schema type goes with the plugin";
    PluginServices::UnregisterEditorPluginServices(services);
    std::filesystem::remove_all(directory);
}

TEST(PoseDriveEditorPlugin, TheLibraryKeepsTheLegacyInteractionTypeReadableButHiddenFromAdd) {
    Plugins::PluginServiceRegistry services;
    ASSERT_TRUE(PluginRuntime::RegisterRuntimePluginServices(services));
    ASSERT_TRUE(PluginServices::RegisterEditorPluginServices(services));
    Plugins::NativePluginRegistry registry;
    Plugins::NativePluginHost host(registry, &services);
    const Plugins::NativePluginLoadResult loaded = host.Load(std::filesystem::path{AE_POSEDRIVE_LIBRARY_PATH});
    ASSERT_TRUE(loaded.IsLoaded()) << loaded.message;

    const Editor::EditorAssetTypeExtension type = Editor::EditorAssetTypes().Find(".asset", kPoseTakedownKind);
    EXPECT_EQ(type.label, "Legacy Interaction");
    EXPECT_TRUE(type.hideFromAdd);
    EXPECT_EQ(type.addGroup, "Animation");

    const std::filesystem::path directory = ::AE::Tests::ScratchRoot() / "posedrive_editor_takedown";
    std::filesystem::remove_all(directory);
    std::filesystem::create_directories(directory);
    const std::filesystem::path file = directory / "Silent.asset";
    ASSERT_TRUE(type.create(file.generic_string()));

    const auto envelope = Asset::ReadAeFile(file);
    ASSERT_TRUE(envelope.has_value());
    EXPECT_EQ(static_cast<std::uint32_t>(envelope->first.assetType), kPoseTakedownKind);
    TakedownSet set;
    const InteractionResult parsed = ParseTakedownSet(std::string(reinterpret_cast<const char*>(envelope->second.data()), envelope->second.size()), set);
    ASSERT_TRUE(parsed.IsValid()) << parsed.message;
    EXPECT_EQ(set.id, "Silent");
    ASSERT_EQ(set.rows.size(), 1U);

    EXPECT_TRUE(host.Unload("ae.posedrive"));
    EXPECT_TRUE(Editor::EditorAssetTypes().Find(".asset", kPoseTakedownKind).extension.empty()) << "the type goes with the plugin";
    PluginServices::UnregisterEditorPluginServices(services);
    std::filesystem::remove_all(directory);
}

TEST(PoseDriveEditorPlugin, TheLibraryAddsTheInteractionTypeAndCreatesAFileTheEngineReads) {
    Plugins::PluginServiceRegistry services;
    ASSERT_TRUE(PluginRuntime::RegisterRuntimePluginServices(services));
    ASSERT_TRUE(PluginServices::RegisterEditorPluginServices(services));
    Plugins::NativePluginRegistry registry;
    Plugins::NativePluginHost host(registry, &services);
    const Plugins::NativePluginLoadResult loaded = host.Load(std::filesystem::path{AE_POSEDRIVE_LIBRARY_PATH});
    ASSERT_TRUE(loaded.IsLoaded()) << loaded.message;

    const Editor::EditorAssetTypeExtension type = Editor::EditorAssetTypes().Find(".asset", kPoseInteractionKind);
    EXPECT_EQ(type.label, "Interaction");
    EXPECT_EQ(type.addGroup, "Animation");

    const std::filesystem::path directory = ::AE::Tests::ScratchRoot() / "posedrive_editor_interaction";
    std::filesystem::remove_all(directory);
    std::filesystem::create_directories(directory);
    const std::filesystem::path file = directory / "Hug.asset";
    ASSERT_TRUE(type.create(file.generic_string()));

    const auto envelope = Asset::ReadAeFile(file);
    ASSERT_TRUE(envelope.has_value());
    EXPECT_EQ(static_cast<std::uint32_t>(envelope->first.assetType), kPoseInteractionKind);
    InteractionSet set;
    const InteractionResult parsed = ParseInteractionSet(std::string(reinterpret_cast<const char*>(envelope->second.data()), envelope->second.size()), set);
    ASSERT_TRUE(parsed.IsValid()) << parsed.message;
    EXPECT_EQ(set.id, "Hug");
    ASSERT_EQ(set.roles.size(), 2U);

    EXPECT_TRUE(host.Unload("ae.posedrive"));
    EXPECT_TRUE(Editor::EditorAssetTypes().Find(".asset", kPoseInteractionKind).extension.empty()) << "the type goes with the plugin";
    PluginServices::UnregisterEditorPluginServices(services);
    std::filesystem::remove_all(directory);
}

} // namespace
} // namespace AE::PoseDrive
