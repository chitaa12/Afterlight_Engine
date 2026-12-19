// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include <array>
#include <filesystem>
#include <optional>
#include <string_view>

#include <gtest/gtest.h>

#include "Support/test_scratch.h"
#include "ae_file_envelope.h"
#include "asset_database.h"
#include "editor.h"
#include "editor_details.h"
#include "engine_core.h"
#include "material_asset.h"
#include "material_graph_asset.h"
#include "mesh_component.h"
#include "primitive_mesh_component.h"
#include "scene_object_type.h"
#include "prism/Views.h"

namespace AE::Editor::Tests {

struct MaterialEditorAccess final {
    static Asset::AssetGuid PublishPicked(EditorDetails& details, const std::filesystem::path& path) {
        return details.PublishPicked(path);
    }
    static auto Preview(Editor& editor) { return editor.m_materialColorPreview.lock(); }
    static void RefreshProjectFileIndex(Editor& editor) { editor.RefreshProjectFileIndex(); }
    static bool SetMaterialGraphParameter(Editor& editor, const std::filesystem::path& path,
                                          const std::string& name, const std::array<float, 4>& value,
                                          const Asset::AssetGuid expected = Asset::kInvalidAssetGuid) {
        return editor.SetMaterialGraphParameter(path, name, value, expected);
    }
};

namespace {

[[nodiscard]] Core::EngineConfig MakeConfig() {
    Core::EngineConfig config{};
    config.headless = true;
    config.logFilePath = "ae_editor_mesh_material_tests.log";
    config.settingsFilePath = "ae_editor_mesh_material_tests_settings.json";
    config.projectSettingsFilePath = "ae_editor_mesh_material_tests_project_settings.json";
    config.inputMapFilePath = "ae_editor_mesh_material_tests_input_map.json";
    config.assetDatabaseFilePath = "ae_editor_mesh_material_tests_assets.json";
    config.saveDirectoryPath = "ae_editor_mesh_material_tests_saves";
    config.shaderCachePath = "ae_editor_mesh_material_tests_shader_cache";
    config.shaderSourceRealDirectory = ::AE::Tests::RepositoryRoot() / "Engine/Runtime/RHI/Shader/built_in";
    config.shaderSourceMountPrefix = "shaders";
    return config;
}

TEST(EditorMeshMaterialTest, MaterialGoesOnTheShapeOrTheModelAndAnEmptyMeshRefusesIt) {
    Core::EngineCore engine(MakeConfig());
    engine.Init();
    ASSERT_TRUE(engine.Load());
    {
        Editor editor(engine.GetServices(), "ae_editor_mesh_material.aescene");
        editor.Init();
        Scene::IEntityManager& em = engine.GetServices().GetEntityManager();
        const Scene::Entity entity = editor.CreateDocumentSceneObject(Scene::Objects::SceneObjectKind::MeshInstance3D);
        ASSERT_NE(entity, Scene::kInvalidEntity);
        editor.SelectEntity(entity);
        Asset::IAssetDatabase& database = engine.GetServices().GetAssetDatabase();
        const Asset::AssetGuid material = database.Register("Skin.aemat");

        // Nothing to draw on yet: refused, the component stays valid.
        EXPECT_FALSE(editor.SetSelectedMeshMaterial(material));
        EXPECT_EQ(em.GetComponent<Scene::MeshComponent>(entity).materialGuid, Asset::kInvalidAssetGuid);

        // A built-in shape takes the material on the shape; the mesh reference stays valid and empty.
        ASSERT_TRUE(editor.SetSelectedMeshSource(Asset::AssetGuid{}, Scene::PrimitiveMeshKind::UVSphere));
        ASSERT_TRUE(editor.SetSelectedMeshMaterial(material));
        ASSERT_TRUE(em.HasComponent<Scene::PrimitiveMeshComponent>(entity));
        EXPECT_EQ(em.GetComponent<Scene::PrimitiveMeshComponent>(entity).materialGuid, material);
        EXPECT_EQ(em.GetComponent<Scene::MeshComponent>(entity).materialGuid, Asset::kInvalidAssetGuid);
        EXPECT_TRUE(Scene::IsMeshComponentValid(em.GetComponent<Scene::MeshComponent>(entity)));

        // Undo and redo restore it.
        ASSERT_TRUE(editor.Undo());
        EXPECT_EQ(em.GetComponent<Scene::PrimitiveMeshComponent>(entity).materialGuid, Asset::kInvalidAssetGuid);
        ASSERT_TRUE(editor.Redo());
        EXPECT_EQ(em.GetComponent<Scene::PrimitiveMeshComponent>(entity).materialGuid, material);

        // Clearing goes through the same slot.
        ASSERT_TRUE(editor.SetSelectedMeshMaterial(Asset::AssetGuid{}));
        EXPECT_EQ(em.GetComponent<Scene::PrimitiveMeshComponent>(entity).materialGuid, Asset::kInvalidAssetGuid);

        // A model takes it on the mesh component.
        const Asset::AssetGuid model = database.Register("Prop.aemodel");
        ASSERT_TRUE(editor.SetSelectedMeshSource(model, std::nullopt));
        ASSERT_TRUE(editor.SetSelectedMeshMaterial(material));
        EXPECT_EQ(em.GetComponent<Scene::MeshComponent>(entity).materialGuid, material);
        EXPECT_FALSE(em.HasComponent<Scene::PrimitiveMeshComponent>(entity));

        editor.Shutdown();
    }
    engine.Shutdown();
}

TEST(EditorMeshMaterialTest, PickingShaderGraphReusesPristineWrapperAcrossMeshesAndReopen) {
    const auto scratch = ::AE::Tests::MakeTestCaseDirectory("pick_shader_material_wrapper");
    const auto content = scratch / "Content";
    ASSERT_TRUE(std::filesystem::create_directories(content));
    const auto graphPath = content / "Glow.ashd";
    const auto occupiedPath = content / "Glow.astd";
    const auto customizedPath = content / "Glow 2.astd";
    const auto wrapperPath = content / "Glow 3.astd";
    const auto ormPath = content / "Packed.astd";
    const auto legacyPath = content / "Legacy.astd";
    ASSERT_TRUE(Asset::SaveMaterialGraphAsset(Asset::CreateDefaultPbrMaterialGraph(), graphPath));

    auto config = MakeConfig();
    config.projectContentRoot = content;
    config.projectSettingsFilePath = scratch / "project.aesettings";
    config.assetDatabaseFilePath = scratch / "assets.json";
    config.logFilePath = scratch / "log.txt";
    config.settingsFilePath = scratch / "settings.json";
    config.inputMapFilePath = scratch / "input_map.json";
    config.saveDirectoryPath = scratch / "saves";
    config.shaderCachePath = scratch / "shader_cache";

    Asset::AssetGuid wrapperGuid;
    {
        Core::EngineCore engine(config);
        engine.Init();
        ASSERT_TRUE(engine.Load());
        auto& services = engine.GetServices();
        auto& database = services.GetAssetDatabase();
        const auto graphGuid = database.Register(graphPath);
        ASSERT_NE(graphGuid, Asset::kInvalidAssetGuid);
        Asset::MaterialAsset standard{};
        standard.shaderGraph = graphGuid;
        ASSERT_TRUE(Asset::SaveMaterialAsset(standard, occupiedPath));
        auto orm = standard;
        orm.kind = Asset::MaterialKind::Orm;
        ASSERT_TRUE(Asset::SaveMaterialAsset(orm, ormPath));
        auto legacy = standard;
        legacy.legacyShaderGraphBinding = true;
        legacy.graphParameters["Tint"] = {0.25F, 0.75F, 0.5F, 1.0F};
        ASSERT_TRUE(Asset::SaveMaterialAsset(legacy, legacyPath));
        Asset::MaterialAsset customized{};
        customized.kind = Asset::MaterialKind::Shader;
        customized.shaderGraph = graphGuid;
        customized.autoGraphMaterial = true;
        customized.graphParameters["glow"] = {0.75F, 0.0F, 0.0F, 0.0F};
        ASSERT_TRUE(Asset::SaveMaterialAsset(customized, customizedPath));
        const auto beforeOccupied = Asset::ReadAeFile(occupiedPath);
        const auto beforeCustomized = Asset::ReadAeFile(customizedPath);
        ASSERT_TRUE(beforeOccupied.has_value());
        ASSERT_TRUE(beforeCustomized.has_value());

        {
            Editor editor(services, scratch / "main.aescene", 16U, &engine);
            editor.Init();
            MaterialEditorAccess::RefreshProjectFileIndex(editor);
            EditorDetails details(editor);
            const auto panel = details.Build();
            const auto findControl = [](const auto& self, const prism::Ref<prism::Widget>& widget,
                                        const std::string_view name) -> prism::Ref<prism::Widget> {
                if (widget->accessName() == name) return widget;
                for (const auto& child : widget->children()) {
                    if (const auto found = self(self, child, name)) return found;
                }
                return {};
            };
            for (int i = 0; i < 2; ++i) {
                const auto entity = editor.CreateDocumentSceneObject(Scene::Objects::SceneObjectKind::MeshInstance3D);
                ASSERT_NE(entity, Scene::kInvalidEntity);
                editor.SelectEntity(entity);
                ASSERT_TRUE(editor.SetSelectedMeshSource(Asset::kInvalidAssetGuid, Scene::PrimitiveMeshKind::Cube));
                const auto picked = MaterialEditorAccess::PublishPicked(details, graphPath);
                ASSERT_NE(picked, Asset::kInvalidAssetGuid);
                if (i == 0) wrapperGuid = picked;
                ASSERT_EQ(picked, wrapperGuid);
                ASSERT_TRUE(editor.SetSelectedMeshMaterial(picked));
                EXPECT_EQ(services.GetEntityManager().GetComponent<Scene::PrimitiveMeshComponent>(entity).materialGuid, picked);
                details.Refresh();
                EXPECT_TRUE(findControl(findControl, panel, "Shader Graph"));
            }

            // Use the actual material inspector callbacks, not a second test-only save
            // path. A staged color reaches the selected material's viewport override but
            // is absent on disk until commit. A cancel clears it without a write.
            const auto ormGuid = database.Register(ormPath);
            ASSERT_TRUE(editor.SetSelectedMeshMaterial(ormGuid));
            details.Refresh();
            const auto albedo = std::dynamic_pointer_cast<prism::ColorField>(
                findControl(findControl, panel, "Albedo Color"));
            ASSERT_TRUE(albedo && albedo->onColorPreview && albedo->onCommit);
            const auto initial = Asset::ReadAeFile(ormPath);
            ASSERT_TRUE(initial);
            const auto stamp = std::filesystem::last_write_time(ormPath);
            const auto stagedColor = prism::Color(64, 125, 200);
            // The field uses display sRGB; previews and serialized values are linear.
            albedo->onColorPreview(stagedColor);
            {
                const auto preview = MaterialEditorAccess::Preview(editor);
                ASSERT_TRUE(preview);
                EXPECT_EQ(preview->material, ormGuid);
                EXPECT_EQ(preview->channel, Render::MaterialColorPreview::Channel::Albedo);
                EXPECT_NEAR(preview->rgb.y, 0.205078736F, 1.0e-6F);
            }
            albedo->onColorPreview(std::nullopt);
            EXPECT_FALSE(MaterialEditorAccess::Preview(editor));
            const auto cancelled = Asset::ReadAeFile(ormPath);
            ASSERT_TRUE(cancelled);
            EXPECT_EQ(cancelled->second, initial->second);
            EXPECT_EQ(std::filesystem::last_write_time(ormPath), stamp);
            albedo->setColor(stagedColor);
            albedo->onCommit();
            Asset::MaterialAsset ormSaved;
            ASSERT_TRUE(Asset::LoadMaterialAsset(ormPath, ormSaved));
            EXPECT_NEAR(ormSaved.albedoColor.r, 0.0512694642F, 1.0e-6F);
            EXPECT_NEAR(ormSaved.albedoColor.g, 0.205078736F, 1.0e-6F);
            EXPECT_NEAR(ormSaved.albedoColor.b, 0.577580452F, 1.0e-6F);
            EXPECT_EQ(ormSaved.kind, Asset::MaterialKind::Orm);
            EXPECT_FALSE(Asset::MaterialUsesShaderGraph(ormSaved));

            for (const auto& path : {occupiedPath, ormPath, legacyPath}) {
                ASSERT_TRUE(editor.SetSelectedMeshMaterial(database.Register(path)));
                details.Refresh();
                EXPECT_FALSE(findControl(findControl, panel, "Shader Graph"));
                EXPECT_FALSE(findControl(findControl, panel, "Open Shader Graph"));
            }
            const auto convert = findControl(findControl, panel, "Convert to Shader Material");
            ASSERT_TRUE(convert);
            EXPECT_TRUE(convert->accessActivate());
            details.Refresh();
            EXPECT_TRUE(findControl(findControl, panel, "Shader Graph"));
            Asset::MaterialAsset converted{};
            ASSERT_TRUE(Asset::LoadMaterialAsset(legacyPath, converted));
            EXPECT_EQ(converted.kind, Asset::MaterialKind::Shader);
            EXPECT_EQ(converted.graphParameters, legacy.graphParameters);
            EXPECT_EQ(converted.shaderGraph, graphGuid);

            EXPECT_FALSE(MaterialEditorAccess::SetMaterialGraphParameter(editor, occupiedPath, "glow",
                                                                 {0.25F, 0.0F, 0.0F, 0.0F}));
            EXPECT_FALSE(MaterialEditorAccess::SetMaterialGraphParameter(editor, wrapperPath, "glow",
                                                                 {0.25F, 0.0F, 0.0F, 0.0F}, wrapperGuid));
            editor.Shutdown();
        }
        EXPECT_EQ(database.Resolve(wrapperGuid), wrapperPath);
        Asset::MaterialAsset wrapped{};
        ASSERT_TRUE(Asset::LoadMaterialAsset(wrapperPath, wrapped));
        EXPECT_EQ(wrapped.kind, Asset::MaterialKind::Shader);
        EXPECT_TRUE(Asset::MaterialUsesShaderGraph(wrapped));
        EXPECT_EQ(wrapped.shaderGraph, graphGuid);
        EXPECT_TRUE(wrapped.autoGraphMaterial);
        EXPECT_FALSE(std::filesystem::exists(content / "Glow 4.astd"));
        const auto afterOccupied = Asset::ReadAeFile(occupiedPath);
        const auto afterCustomized = Asset::ReadAeFile(customizedPath);
        ASSERT_TRUE(afterOccupied.has_value());
        ASSERT_TRUE(afterCustomized.has_value());
        EXPECT_EQ(afterOccupied->second, beforeOccupied->second);
        EXPECT_EQ(afterCustomized->second, beforeCustomized->second);
        engine.Shutdown();
    }
    // Even if a lower-numbered path becomes vacant, reopening must not create a second wrapper.
    ASSERT_TRUE(std::filesystem::remove(occupiedPath));
    {
        Core::EngineCore engine(config);
        engine.Init();
        ASSERT_TRUE(engine.Load());
        {
            Editor editor(engine.GetServices(), scratch / "main.aescene", 16U, &engine);
            editor.Init();
            MaterialEditorAccess::RefreshProjectFileIndex(editor);
            EditorDetails details(editor);
            EXPECT_EQ(MaterialEditorAccess::PublishPicked(details, graphPath), wrapperGuid);
            EXPECT_FALSE(std::filesystem::exists(occupiedPath));
            EXPECT_FALSE(std::filesystem::exists(content / "Glow 4.astd"));
            editor.Shutdown();
        }
        engine.Shutdown();
    }
    std::filesystem::remove_all(scratch);
}

} // namespace
} // namespace AE::Editor::Tests
