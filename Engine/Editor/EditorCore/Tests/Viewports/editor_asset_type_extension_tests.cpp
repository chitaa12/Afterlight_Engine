// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "editor_asset_type_extension.h"
#include "ae_file_envelope.h"
#include "editor.h"
#include "Support/test_scratch.h"

#include <cstddef>
#include <vector>

#include <gtest/gtest.h>

namespace AE::Editor {
namespace {

EditorAssetTypeExtension Make(const std::string& extension) {
    EditorAssetTypeExtension entry;
    entry.extension = extension;
    entry.label = "Thing";
    entry.addGroup = "Animation";
    entry.create = [](const std::filesystem::path&) { return true; };
    entry.open = [](const std::filesystem::path&) { return true; };
    return entry;
}

TEST(EditorAssetTypeRegistryTest, RegistersFindsAndUnregisters) {
    EditorAssetTypeRegistry registry;
    ASSERT_TRUE(registry.Register(Make(".aething")));
    EXPECT_EQ(registry.Count(), 1U);
    EXPECT_EQ(registry.Find(".aething").label, "Thing");
    EXPECT_TRUE(registry.Find(".other").extension.empty());
    EXPECT_FALSE(registry.Register(Make(".aething"))) << "the extension is taken";
    EXPECT_TRUE(registry.Unregister(".aething"));
    EXPECT_FALSE(registry.Unregister(".aething"));
    EXPECT_EQ(registry.Count(), 0U);
}

TEST(EditorAssetTypeRegistryTest, RefusesWhatTheTableCouldNotUse) {
    EditorAssetTypeRegistry registry;
    EXPECT_FALSE(registry.Register(Make("")));
    EXPECT_FALSE(registry.Register(Make(".")));
    EXPECT_FALSE(registry.Register(Make("aething"))) << "no dot";
    EXPECT_FALSE(registry.Register(Make(".AeThing"))) << "not lower case";
    EditorAssetTypeExtension noOpen = Make(".aea");
    noOpen.open = nullptr;
    EXPECT_FALSE(registry.Register(noOpen));
    EditorAssetTypeExtension noCreate = Make(".aeb");
    noCreate.create = nullptr;
    EXPECT_FALSE(registry.Register(noCreate));
    EditorAssetTypeExtension noLabel = Make(".aec");
    noLabel.label.clear();
    EXPECT_FALSE(registry.Register(noLabel));
    EXPECT_EQ(registry.Count(), 0U);
}

TEST(EditorAssetTypeRegistryTest, ListsInRegistrationOrder) {
    EditorAssetTypeRegistry registry;
    ASSERT_TRUE(registry.Register(Make(".aeb")));
    ASSERT_TRUE(registry.Register(Make(".aea")));
    const auto list = registry.List();
    ASSERT_EQ(list.size(), 2U);
    EXPECT_EQ(list[0].extension, ".aeb");
    EXPECT_EQ(list[1].extension, ".aea");
}

TEST(EditorFilePickerNativeKindTest, SeparatesClipLibraryAndMontageWithSameExtension) {
    const auto scratch = ::AE::Tests::MakeTestCaseDirectory("file_picker_native_kind");
    const auto clip = scratch / "walk.acast";
    const auto library = scratch / "locomotion.asset";
    const auto olderLibrary = scratch / "older_locomotion.acast";
    const auto montage = scratch / "sequence.acast";
    const auto prefab = scratch / "character.asset";
    const auto wrongSuffix = scratch / "misnamed_clip.asset";
    const std::vector payload{std::byte{1}};
    ASSERT_TRUE(Asset::WriteAeFile(clip, Asset::AssetKind::Animation, payload));
    ASSERT_TRUE(Asset::WriteAeFile(library, Asset::AssetKind::AnimationLibrary, payload));
    ASSERT_TRUE(Asset::WriteAeFile(olderLibrary, Asset::AssetKind::AnimationLibrary, payload));
    ASSERT_TRUE(Asset::WriteAeFile(montage, Asset::AssetKind::MotionMontage, payload));
    ASSERT_TRUE(Asset::WriteAeFile(prefab, Asset::AssetKind::Prefab, payload));
    ASSERT_TRUE(Asset::WriteAeFile(wrongSuffix, Asset::AssetKind::Animation, payload));

    FilePickerRequest request;
    EXPECT_TRUE(request.MatchesRequiredAssetKind(prefab));
    request.requiredAssetKind = Asset::AssetKind::Animation;
    EXPECT_TRUE(request.MatchesRequiredAssetKind(clip));
    EXPECT_FALSE(request.MatchesRequiredAssetKind(library));
    EXPECT_FALSE(request.MatchesRequiredAssetKind(olderLibrary));
    EXPECT_FALSE(request.MatchesRequiredAssetKind(montage));
    EXPECT_FALSE(request.MatchesRequiredAssetKind(wrongSuffix));
    request.requiredAssetKind = Asset::AssetKind::AnimationLibrary;
    EXPECT_TRUE(request.MatchesRequiredAssetKind(library));
    EXPECT_TRUE(request.MatchesRequiredAssetKind(olderLibrary));
    EXPECT_FALSE(request.MatchesRequiredAssetKind(clip));
    EXPECT_FALSE(request.MatchesRequiredAssetKind(montage));
    EXPECT_FALSE(request.MatchesRequiredAssetKind(prefab));
    EXPECT_FALSE(request.MatchesRequiredAssetKind(scratch / "missing.acast"));
}

} // namespace
} // namespace AE::Editor
