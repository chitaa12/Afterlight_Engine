// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include <chrono>
#include <filesystem>
#include <string_view>
#include <thread>

#include <gtest/gtest.h>

#include "Support/test_scratch.h"
#include "anim_graph/editor_anim_graph_panel.h"
#include "anim_graph/editor_blend_space_view.h"
#include "animation_clip_asset.h"
#include "asset_database.h"
#include "editor.h"
#include "engine_core.h"
#include "prism/Controls.h"
#include "scene_object_type.h"
#include "skeleton_3d.h"

namespace AE::Editor {
namespace {

template<class Widget>
Widget* FindWidget(prism::Widget& root, const std::string_view tooltip = {}) {
    if (auto* result = dynamic_cast<Widget*>(&root); result != nullptr && (tooltip.empty() || root.tooltip() == tooltip)) {
        return result;
    }
    for (const auto& child : root.children()) {
        if (auto* result = FindWidget<Widget>(*child, tooltip); result != nullptr) {
            return result;
        }
    }
    return nullptr;
}

class BlendSpacePreviewTest : public testing::TestWithParam<bool> {};

TEST_P(BlendSpacePreviewTest, DraggingUpdatesTheBlendWithoutPausingOrRewinding) {
    const bool twoDimensional = GetParam();
    const auto scratch = ::AE::Tests::MakeTestCaseDirectory(twoDimensional ? "blend_preview_2d" : "blend_preview_1d");
    const auto content = scratch / "Content";
    std::filesystem::create_directories(content);
    const auto clipPath = content / "Lift.acast";
    Asset::AnimationClipAsset clip;
    clip.clipId = "Lift";
    clip.durationSeconds = 5.0;
    Asset::AnimationAssetSample start;
    Asset::AnimationAssetSample end;
    end.timeSeconds = 5.0;
    end.pose.position.y = 5.0F;
    clip.bones = {Asset::AnimationAssetBoneTrack{"Hips", {start, end}}};
    ASSERT_TRUE(Asset::SaveAnimationClipAsset(clip, clipPath));

    Core::EngineConfig config{};
    config.headless = true;
    config.projectContentRoot = content;
    config.projectSettingsFilePath = scratch / "project.aesettings";
    config.assetDatabaseFilePath = scratch / "assets.json";
    config.logFilePath = scratch / "editor.log";
    config.settingsFilePath = scratch / "settings.json";
    config.inputMapFilePath = scratch / "input.json";
    config.saveDirectoryPath = scratch / "saves";
    config.shaderCachePath = scratch / "shaders";
    config.shaderSourceRealDirectory = ::AE::Tests::RepositoryRoot() / "Engine/Runtime/RHI/Shader/built_in";
    config.shaderSourceMountPrefix = "shaders";
    Core::EngineCore engine(config);
    engine.Init();
    ASSERT_TRUE(engine.Load());
    {
        Editor editor(engine.GetServices(), scratch / "main.aescene", 100U, &engine);
        editor.SetDocumentSceneFactory([&engine] { return engine.CreateDocumentScene(); });
        editor.Init();
        const auto created = editor.CreateContentCatalogueItem("character", content);
        ASSERT_TRUE(created.has_value());
        ASSERT_TRUE(editor.OpenEntityEditor(*created));
        for (int i = 0; i < 5000 && editor.IsEntityEditorLoading(); ++i) {
            editor.Tick();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        ASSERT_FALSE(editor.IsEntityEditorLoading());
        ASSERT_NE(editor.GetEntityEditorRoot(), Scene::kInvalidEntity);

        {
            const Editor::EntityDocumentScope scope(editor);
            ASSERT_TRUE(scope.Active());
            auto& services = editor.GetActiveServices();
            auto& em = services.GetEntityManager();
            const auto clipGuid = services.GetAssetDatabase().Register(clipPath);
            ASSERT_NE(clipGuid, Asset::AssetGuid{});

            editor.SelectEntity(editor.GetEntityEditorRoot());
            const auto skeleton = editor.CreateDocumentSceneObject(Scene::Objects::SceneObjectKind::Skeleton3D);
            ASSERT_NE(skeleton, Scene::kInvalidEntity);
            Scene::SkeletonBone hips;
            hips.name = "Hips";
            em.GetComponent<Scene::Skeleton3DComponent>(skeleton).bones = {hips};
            editor.SelectEntity(skeleton);
            const auto tree = editor.CreateDocumentSceneObject(Scene::Objects::SceneObjectKind::AnimationGraph);
            ASSERT_NE(tree, Scene::kInvalidEntity);
            editor.SelectEntity(tree);
            const auto graph = [&]() -> Scene::AnimationGraphComponent& {
                return em.GetComponent<Scene::AnimationGraphComponent>(tree);
            };
            auto& component = graph();
            Scene::AnimationGraphNode& space = component.nodes.at(1U);
            space.kind = twoDimensional ? Scene::AnimationGraphNodeKind::BlendSpace2D : Scene::AnimationGraphNodeKind::BlendSpace1D;
            space.areaMin = {0.0F, 0.0F};
            space.areaMax = {1.0F, 1.0F};
            space.value = 0.25F;
            space.blendPoints = {Scene::AnimationBlendPoint{{0.0F, 0.0F}, clipGuid},
                                 Scene::AnimationBlendPoint{{1.0F, 0.0F}, clipGuid}};
            if (twoDimensional) {
                space.blendPoints.push_back(Scene::AnimationBlendPoint{{0.0F, 1.0F}, clipGuid});
                component.parameters = {Scene::AnimationParameter{"position", Scene::AnimationParameterType::Vector3}};
                component.parameters[0].vector = {0.25F, 0.25F, 0.0F};
                space.parameter = "position";
            }
            const auto originalSettings = component;
            const auto nodeId = space.id;

            EditorAnimGraphPanel panel(editor);
            const auto ui = panel.Build();
            panel.Refresh(0.0, true);
            panel.OpenFocus(nodeId);
            auto* view = FindWidget<BlendSpaceView>(*ui);
            ASSERT_NE(view, nullptr);
            auto* pause = FindWidget<prism::Button>(*ui, "Pause / play the preview");
            ASSERT_NE(pause, nullptr);

            // The real preview loads the registered clip asynchronously. Wait for a clock to start.
            const auto time = [&] {
                const auto& states = graph().nodeStates;
                return states.size() > 1U && !states[1].pointTimes.empty() ? states[1].pointTimes[0] : 0.0;
            };
            for (int i = 0; i < 2000 && time() == 0.0; ++i) {
                editor.Tick();
                panel.Refresh(0.05, true);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            ASSERT_GT(time(), 0.0);

            view->arrange({0.0F, 0.0F, 600.0F, 350.0F});
            const auto press = [](const float x, const float y) {
                prism::MouseEvent event{};
                event.pos = {x, y};
                event.button = prism::MouseButton::Left;
                return event;
            };
            // Select Move, then drag the red preview cross (not a stored animation point).
            ASSERT_TRUE(view->onMouseDown(press(30.0F, 16.0F)));
            const auto startDrag = press(185.0F, 219.0F);
            const auto finishDrag = press(315.0F, 198.0F);
            const auto weightsBefore = graph().nodeStates[1].pointWeights;
            const double before = time();
            ASSERT_TRUE(view->onMouseDown(startDrag));
            ASSERT_TRUE(view->onMouseMove(finishDrag));
            panel.Refresh(0.05, true);
            EXPECT_GT(time(), before);
            EXPECT_NE(graph().nodeStates[1].pointWeights, weightsBefore);
            const double held = time();
            ASSERT_TRUE(view->onMouseUp(finishDrag));
            EXPECT_DOUBLE_EQ(time(), held) << "committing the drag must not rewind the clips";
            panel.Refresh(0.05, true);
            EXPECT_GT(time(), held);

            ASSERT_TRUE(editor.Undo());
            EXPECT_TRUE(graph().HasSameSettings(originalSettings)) << "one undo restores the entire drag";
            panel.Refresh(0.05, true);
            pause->onClick();
            const double paused = time();
            view->arrange({0.0F, 0.0F, 600.0F, 350.0F});
            ASSERT_TRUE(view->onMouseDown(startDrag));
            ASSERT_TRUE(view->onMouseMove(finishDrag));
            panel.Refresh(0.05, true);
            EXPECT_DOUBLE_EQ(time(), paused) << "an explicit Pause must still hold the clip";
            ASSERT_TRUE(view->onMouseUp(finishDrag));
            EXPECT_DOUBLE_EQ(time(), paused);
            pause->onClick();
            panel.Refresh(0.05, true);
            EXPECT_GT(time(), paused);
        }
        editor.Shutdown();
    }
    engine.Shutdown();
}

INSTANTIATE_TEST_SUITE_P(OneAndTwoDimensions, BlendSpacePreviewTest, testing::Bool());

} // namespace
} // namespace AE::Editor
