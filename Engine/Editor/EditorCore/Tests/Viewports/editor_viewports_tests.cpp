// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <thread>
#include <utility>

#include <gtest/gtest.h>

#include "Support/test_scratch.h"
#include "editor.h"
#include "engine_core.h"
#include "i_entity_manager.h"
#include "mesh_asset.h"
#include "mesh_component.h"
#include "scene_object_type.h"
#include "vector2.h"

namespace AE::Editor::Tests {
namespace {

[[nodiscard]] Core::EngineConfig MakeViewportTestConfig() {
    Core::EngineConfig config{};
    config.headless = true;
    config.logFilePath = "ae_editor_viewports_tests.log";
    config.settingsFilePath = "ae_editor_viewports_tests_settings.json";
    config.projectSettingsFilePath = "ae_editor_viewports_tests_project_settings.json";
    config.inputMapFilePath = "ae_editor_viewports_tests_input_map.json";
    config.assetDatabaseFilePath = "ae_editor_viewports_tests_assets.json";
    config.saveDirectoryPath = "ae_editor_viewports_tests_saves";
    config.shaderCachePath = "ae_editor_viewports_tests_shader_cache";
    config.shaderSourceRealDirectory = ::AE::Tests::RepositoryRoot() / "Engine/Runtime/RHI/Shader/built_in";
    config.shaderSourceMountPrefix = "shaders";
    return config;
}

TEST(EditorViewportsTest, DefaultEditorStartsWithAllSevenViewportSlotsUnbound) {
    Core::EngineCore engine(MakeViewportTestConfig());
    engine.Init();
    ASSERT_TRUE(engine.Load());

    {
        Editor editor(engine.GetServices(), "ae_editor_viewports_default.aescene");
        editor.Init();

        const Editor::EditorViewports& viewports = editor.GetEditorViewports();
        EXPECT_FALSE(static_cast<bool>(viewports.level));
        EXPECT_FALSE(static_cast<bool>(viewports.cameraPreview));
        EXPECT_FALSE(static_cast<bool>(viewports.entity));
        EXPECT_FALSE(static_cast<bool>(viewports.widgetPreview));
        EXPECT_FALSE(static_cast<bool>(viewports.retarget));
        EXPECT_FALSE(static_cast<bool>(viewports.montage));
        EXPECT_FALSE(static_cast<bool>(viewports.vfx));

        editor.Shutdown();
    }

    engine.Shutdown();
}

TEST(EditorViewportsTest, SavedEntityUsesAentityAndOlderPrefabPathsStillPlace) {
    const auto root = ::AE::Tests::MakeTestCaseDirectory("editor_entity_asset_paths");
    const auto content = root / "Content";
    ASSERT_TRUE(std::filesystem::create_directories(content));
    Core::EngineCore engine(MakeViewportTestConfig());
    engine.Init();
    ASSERT_TRUE(engine.Load());
    {
        Editor editor(engine.GetServices(), root / "level.aescene", 100U, &engine);
        editor.Init();
        const auto entity = editor.CreateContentCatalogueItem("character", content);
        ASSERT_TRUE(entity.has_value());
        EXPECT_EQ(*entity, content / "Character.aentity");

        FilePickerRequest picker;
        picker.requiredAssetKind = Asset::AssetKind::Prefab;
        EXPECT_TRUE(picker.MatchesRequiredAssetKind(*entity));
        EXPECT_NE(editor.PlaceEntityAsset(*entity), Scene::kInvalidEntity);
        for (const std::string_view ext : {".aent", ".aeprefab", ".apfb", ".asset"}) {
            const auto legacy = content / ("OldCharacter" + std::string{ext});
            ASSERT_TRUE(std::filesystem::copy_file(*entity, legacy));
            EXPECT_TRUE(picker.MatchesRequiredAssetKind(legacy));
            EXPECT_NE(editor.PlaceEntityAsset(legacy), Scene::kInvalidEntity) << ext;
        }
        const auto unrelated = content / "Foreign.asset";
        ASSERT_TRUE(Asset::WriteAeFile(unrelated, Asset::AssetKind::Mesh, {}));
        EXPECT_FALSE(picker.MatchesRequiredAssetKind(unrelated));
        EXPECT_EQ(editor.PlaceEntityAsset(unrelated), Scene::kInvalidEntity);
        editor.Shutdown();
    }
    engine.Shutdown();
}

TEST(EditorViewportsTest, HeavyMeshAssignmentWaitsForLoadAndCannotMutateAnotherSelection) {
    const auto root = ::AE::Tests::MakeTestCaseDirectory("editor_heavy_mesh_assignment");
    const auto content = root / "Content";
    ASSERT_TRUE(std::filesystem::create_directories(content));
    const auto asset = content / "Large.asset";
    Asset::MeshAsset mesh;
    mesh.vertices = {
        Asset::MeshVertex{{0.0F, 0.0F, 0.0F}, {0.0F, 1.0F, 0.0F}, 0.0F, 0.0F},
        Asset::MeshVertex{{1.0F, 0.0F, 0.0F}, {0.0F, 1.0F, 0.0F}, 1.0F, 0.0F},
        Asset::MeshVertex{{0.0F, 1.0F, 0.0F}, {0.0F, 1.0F, 0.0F}, 0.0F, 1.0F},
    };
    mesh.indices = {0U, 1U, 2U};
    mesh.localBounds = Math::Aabb{{0.0F, 0.0F, 0.0F}, {1.0F, 1.0F, 0.0F}};
    ASSERT_TRUE(Asset::SaveMeshAsset(mesh, asset));
    EXPECT_LT(std::filesystem::file_size(asset), 4U * 1024U * 1024U);
    // A sparse tail keeps this test cheap while exercising the interactive large-file gate.
    std::filesystem::resize_file(asset, 5U * 1024U * 1024U);

    auto config = MakeViewportTestConfig();
    config.projectContentRoot = content;
    config.projectRootDirectory = root;
    config.assetDatabaseFilePath = root / "assets.json";
    Core::EngineCore engine(config);
    engine.Init();
    ASSERT_TRUE(engine.Load());
    {
        Editor editor(engine.GetServices(), root / "level.aescene", 100U, &engine);
        editor.Init();
        using Kind = Scene::Objects::SceneObjectKind;
        const auto first = editor.CreateDocumentSceneObject(Kind::MeshInstance3D);
        const auto second = editor.CreateDocumentSceneObject(Kind::MeshInstance3D);
        ASSERT_NE(first, Scene::kInvalidEntity);
        ASSERT_NE(second, Scene::kInvalidEntity);
        auto& entities = engine.GetServices().GetEntityManager();
        const auto original = entities.GetComponent<Scene::MeshComponent>(first).meshGuid;
        const auto other = entities.GetComponent<Scene::MeshComponent>(second).meshGuid;
        const auto pump = [&] {
            const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(3);
            while (!editor.GetHeavyMeshLoadingStatus().empty() && std::chrono::steady_clock::now() < end) {
                editor.Tick();
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
            return editor.GetHeavyMeshLoadingStatus().empty();
        };
        editor.SelectEntity(first);
        ASSERT_TRUE(editor.TryQueueHeavyMeshAssignment(asset));
        EXPECT_FALSE(editor.GetHeavyMeshLoadingStatus().empty());
        EXPECT_EQ(entities.GetComponent<Scene::MeshComponent>(first).meshGuid, original);
        editor.SelectEntity(second);
        ASSERT_TRUE(pump());
        EXPECT_EQ(entities.GetComponent<Scene::MeshComponent>(first).meshGuid, original);
        EXPECT_EQ(entities.GetComponent<Scene::MeshComponent>(second).meshGuid, other);
        editor.SelectEntity(first);
        ASSERT_TRUE(editor.TryQueueHeavyMeshAssignment(asset));
        ASSERT_TRUE(pump());
        EXPECT_NE(entities.GetComponent<Scene::MeshComponent>(first).meshGuid, original);
        ASSERT_TRUE(editor.TryQueueHeavyMeshPlacement(asset, Scene::kInvalidEntity));
        EXPECT_EQ(editor.GetSelectedEntity(), first);
        ASSERT_TRUE(pump());
        EXPECT_NE(editor.GetSelectedEntity(), first);

        editor.Shutdown();
    }
    engine.Shutdown();
}

TEST(EditorViewportsTest, IndividualViewportSettersIsolateEachWindowSlot) {
    Core::EngineCore engine(MakeViewportTestConfig());
    engine.Init();
    ASSERT_TRUE(engine.Load());

    {
        Editor editor(engine.GetServices(), "ae_editor_viewports_isolated.aescene");
        editor.Init();

        std::array<int, 7> callCounts{};
        const auto makeCallback = [&callCounts](const std::size_t slotIndex, const std::uint64_t textureId) {
            return [&callCounts, slotIndex, textureId](const Math::Vector2& availableSize,
                                                       Math::Vector2& outUsedSize,
                                                       const Editor::ViewportOverlayState& /*overlayState*/) {
                ++callCounts[slotIndex];
                outUsedSize = availableSize;
                return textureId;
            };
        };

        editor.SetLevelViewportRenderer(makeCallback(0U, 101U));
        EXPECT_TRUE(static_cast<bool>(editor.GetEditorViewports().level));
        EXPECT_FALSE(static_cast<bool>(editor.GetEditorViewports().cameraPreview));
        EXPECT_FALSE(static_cast<bool>(editor.GetEditorViewports().entity));
        EXPECT_FALSE(static_cast<bool>(editor.GetEditorViewports().widgetPreview));
        EXPECT_FALSE(static_cast<bool>(editor.GetEditorViewports().retarget));
        EXPECT_FALSE(static_cast<bool>(editor.GetEditorViewports().montage));
        EXPECT_FALSE(static_cast<bool>(editor.GetEditorViewports().vfx));

        editor.SetCameraPreviewViewportRenderer(makeCallback(1U, 102U));
        editor.SetEntityViewportRenderer(makeCallback(2U, 103U));
        editor.SetWidgetPreviewViewportRenderer(makeCallback(3U, 104U));
        editor.SetRetargetViewportRenderer(makeCallback(4U, 105U));
        editor.SetMontageViewportRenderer(makeCallback(5U, 106U));
        editor.SetVfxViewportRenderer(makeCallback(6U, 107U));

        const Editor::EditorViewports& viewports = editor.GetEditorViewports();
        const Editor::ViewportOverlayState overlay{};
        Math::Vector2 used{0.0F, 0.0F};

        EXPECT_EQ(viewports.level(Math::Vector2{1280.0F, 720.0F}, used, overlay), 101U);
        EXPECT_FLOAT_EQ(used.x, 1280.0F);
        EXPECT_FLOAT_EQ(used.y, 720.0F);

        EXPECT_EQ(viewports.cameraPreview(Math::Vector2{320.0F, 180.0F}, used, overlay), 102U);
        EXPECT_FLOAT_EQ(used.x, 320.0F);
        EXPECT_FLOAT_EQ(used.y, 180.0F);

        EXPECT_EQ(viewports.entity(Math::Vector2{800.0F, 600.0F}, used, overlay), 103U);
        EXPECT_EQ(viewports.widgetPreview(Math::Vector2{400.0F, 400.0F}, used, overlay), 104U);
        EXPECT_EQ(viewports.retarget(Math::Vector2{640.0F, 480.0F}, used, overlay), 105U);
        EXPECT_EQ(viewports.montage(Math::Vector2{720.0F, 540.0F}, used, overlay), 106U);
        EXPECT_EQ(viewports.vfx(Math::Vector2{512.0F, 512.0F}, used, overlay), 107U);

        for (const int count : callCounts) {
            EXPECT_EQ(count, 1);
        }

        editor.Shutdown();
    }

    engine.Shutdown();
}

TEST(EditorViewportsTest, BulkSetAndClearManageAllSevenViewportCallbacksCleanly) {
    Core::EngineCore engine(MakeViewportTestConfig());
    engine.Init();
    ASSERT_TRUE(engine.Load());

    {
        Editor editor(engine.GetServices(), "ae_editor_viewports_bulk.aescene");
        editor.Init();

        Editor::EditorViewports batch{};
        const auto makeStatic = [](const std::uint64_t textureId) {
            return [textureId](const Math::Vector2& availableSize, Math::Vector2& outUsedSize,
                               const Editor::ViewportOverlayState& /*overlayState*/) {
                outUsedSize = availableSize;
                return textureId;
            };
        };
        batch.level = makeStatic(201U);
        batch.cameraPreview = makeStatic(202U);
        batch.entity = makeStatic(203U);
        batch.widgetPreview = makeStatic(204U);
        batch.retarget = makeStatic(205U);
        batch.montage = makeStatic(206U);
        batch.vfx = makeStatic(207U);
        editor.SetEditorViewports(std::move(batch));

        const Editor::ViewportOverlayState overlay{};
        Math::Vector2 used{0.0F, 0.0F};
        EXPECT_EQ(editor.GetEditorViewports().level(Math::Vector2{640.0F, 360.0F}, used, overlay), 201U);
        EXPECT_EQ(editor.GetEditorViewports().cameraPreview(Math::Vector2{200.0F, 120.0F}, used, overlay), 202U);
        EXPECT_EQ(editor.GetEditorViewports().entity(Math::Vector2{640.0F, 360.0F}, used, overlay), 203U);
        EXPECT_EQ(editor.GetEditorViewports().widgetPreview(Math::Vector2{256.0F, 256.0F}, used, overlay), 204U);
        EXPECT_EQ(editor.GetEditorViewports().retarget(Math::Vector2{500.0F, 500.0F}, used, overlay), 205U);
        EXPECT_EQ(editor.GetEditorViewports().montage(Math::Vector2{500.0F, 500.0F}, used, overlay), 206U);
        EXPECT_EQ(editor.GetEditorViewports().vfx(Math::Vector2{500.0F, 500.0F}, used, overlay), 207U);

        editor.ClearEditorViewports();
        EXPECT_FALSE(static_cast<bool>(editor.GetEditorViewports().level));
        EXPECT_FALSE(static_cast<bool>(editor.GetEditorViewports().cameraPreview));
        EXPECT_FALSE(static_cast<bool>(editor.GetEditorViewports().entity));
        EXPECT_FALSE(static_cast<bool>(editor.GetEditorViewports().widgetPreview));
        EXPECT_FALSE(static_cast<bool>(editor.GetEditorViewports().retarget));
        EXPECT_FALSE(static_cast<bool>(editor.GetEditorViewports().montage));
        EXPECT_FALSE(static_cast<bool>(editor.GetEditorViewports().vfx));

        const EditorViewportInput input{};
        Editor::WidgetPreviewRequest widgetRequest{};
        widgetRequest.assetPath = "assets/NonExistent.aentity";
        EXPECT_EQ(editor.RenderWidgetPreview(widgetRequest, Math::Vector2{256.0F, 256.0F}, used), 0U);
        EXPECT_EQ(editor.RenderMontagePreview(Math::Vector2{256.0F, 256.0F}, used, input), 0U);
        EXPECT_EQ(editor.RenderVfxPreview(Math::Vector2{256.0F, 256.0F}, used, input), 0U);

        editor.Shutdown();
    }

    engine.Shutdown();
}

} // namespace
} // namespace AE::Editor::Tests
