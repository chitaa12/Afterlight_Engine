// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "Support/test_scratch.h"
#include "animation_clip_asset.h"
#include "animation_library_asset.h"
#include "editor.h"
#include "engine_core.h"
#include "motion_montage_asset.h"

#include <filesystem>

#include <gtest/gtest.h>

namespace AE::Editor {
namespace {

TEST(AnimationLibraryFolderTest, NewlyOpenedLibraryKeepsItsFirstQueuedClips) {
    const auto root = ::AE::Tests::MakeTestCaseDirectory("animation_library_first_queue");
    const auto content = root / "Content";
    const auto folder = content / "Walks";
    std::filesystem::create_directories(folder);
    Asset::AnimationClipAsset clip;
    clip.clipId = "Walk";
    clip.durationSeconds = 1.0;
    clip.samples = {{0.0, {}}, {1.0, {}}};
    ASSERT_TRUE(Asset::SaveAnimationClipAsset(clip, folder / "Walk.acast"));
    ASSERT_TRUE(Asset::SaveMotionMontageAsset({}, folder / "NotAClip.acast"));

    Core::EngineConfig config{};
    config.headless = true;
    config.projectContentRoot = content;
    config.logFilePath = root / "editor.log";
    config.settingsFilePath = root / "settings.json";
    config.projectSettingsFilePath = root / "project.aesettings";
    config.assetDatabaseFilePath = root / ".aeassetdb";
    config.saveDirectoryPath = root / "saves";
    config.shaderCachePath = root / "shader_cache";
    Core::EngineCore engine(config);
    engine.Init();
    ASSERT_TRUE(engine.Load());
    {
        Editor editor(engine.GetServices(), root / "main.aescene", 100U, &engine);
        editor.Init();
        auto& services = engine.GetServices();
        ASSERT_TRUE(services.GetProjectFileIndex().Refresh(services.GetAssetDatabase()));
        const auto path = editor.CreateAnimationLibraryFromFolder("Walks");
        ASSERT_TRUE(path);
        EXPECT_EQ(*path, folder / "Walks.asset");
        EXPECT_TRUE(editor.IsAnimationLibraryWindowOpen());
        ASSERT_TRUE(editor.IsAnimationLibraryAddQueueActive());
        EXPECT_FALSE(editor.PollAnimationLibraryAddQueue(1U, 1.0));
        Asset::AnimationLibraryAsset loaded;
        ASSERT_TRUE(Asset::LoadAnimationLibraryAsset(*path, loaded));
        ASSERT_EQ(loaded.entries.size(), 1U);
        EXPECT_EQ(loaded.entries.front().name, "Walk");
        editor.Shutdown();
    }
    engine.Shutdown();
}

} // namespace
} // namespace AE::Editor
