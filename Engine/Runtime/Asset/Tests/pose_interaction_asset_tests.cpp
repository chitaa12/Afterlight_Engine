// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "pose_interaction_asset.h"

#include <filesystem>
#include <string>

#include <gtest/gtest.h>

#include "Support/test_scratch.h"

#include "ae_file_envelope.h"
#include "animation_library_asset.h"
#include "asset_type_registry.h"

namespace AE::Asset::Tests {
namespace {

std::filesystem::path TestPath(const char* const name) {
    return ::AE::Tests::ScratchRoot() / name;
}

PoseInteractionAsset MakeAsset() {
    return PoseInteractionAsset{"parkour", R"({"schemaVersion":1,"id":"parkour","inputs":[],"routes":[]})"};
}

} // namespace

TEST(PoseInteractionAssetTest, GenericAssetExtensionUsesTheEnvelopeKind) {
    const auto path = TestPath("pose_interaction_asset_tests_kind.asset");
    ASSERT_TRUE(SavePoseInteractionAsset(MakeAsset(), path));
    EXPECT_EQ(ExpectedAssetKindForPath(path), AssetKind::PoseInteraction);
    EXPECT_FALSE(ExpectedAssetKindForExtension("asset").has_value());
    EXPECT_TRUE(IsCookableNativeEnvelopeExtension(".ASSET"));
    EXPECT_FALSE(ExpectedAssetKindForExtension("aeinteraction").has_value());
    EXPECT_FALSE(IsCookableNativeEnvelopeExtension(".AEINTERACTION"));
    std::filesystem::remove(path);
}

TEST(PoseInteractionAssetTest, SaveThenLoadRoundTripsTheText) {
    const std::filesystem::path path = TestPath("ae_pose_interaction_round_trip.asset");
    std::filesystem::remove(path);
    const PoseInteractionAsset original = MakeAsset();
    ASSERT_TRUE(SavePoseInteractionAsset(original, path));
    PoseInteractionAsset reloaded;
    ASSERT_TRUE(LoadPoseInteractionAsset(path, reloaded));
    EXPECT_EQ(reloaded, original);
    std::filesystem::remove(path);
}

TEST(PoseInteractionAssetTest, ValidationRefusesWhatCannotBeStored) {
    const auto invalid = [](const auto& change) {
        PoseInteractionAsset asset = MakeAsset();
        change(asset);
        return !IsPoseInteractionAssetValid(asset);
    };
    EXPECT_FALSE(invalid([](PoseInteractionAsset&) {}));
    EXPECT_TRUE(invalid([](PoseInteractionAsset& a) { a.setId.clear(); }));
    EXPECT_TRUE(invalid([](PoseInteractionAsset& a) { a.setId = "bad id"; a.json = R"({"id":"bad id"})"; }));
    EXPECT_TRUE(invalid([](PoseInteractionAsset& a) { a.setId = std::string(kMaximumPoseInteractionIdBytes + 1U, 'x'); }));
    EXPECT_TRUE(invalid([](PoseInteractionAsset& a) { a.json.clear(); }));
    EXPECT_TRUE(invalid([](PoseInteractionAsset& a) { a.json = "not json"; }));
    EXPECT_TRUE(invalid([](PoseInteractionAsset& a) { a.json = "[]"; }));
    EXPECT_TRUE(invalid([](PoseInteractionAsset& a) { a.json = R"({"id":"other"})"; }));
    EXPECT_TRUE(invalid([](PoseInteractionAsset& a) { a.json = R"({"id":7})"; }));
}

TEST(PoseInteractionAssetTest, AnInvalidAssetIsNotWritten) {
    const std::filesystem::path path = TestPath("ae_pose_interaction_invalid.asset");
    std::filesystem::remove(path);
    PoseInteractionAsset bad = MakeAsset();
    bad.json = "nope";
    EXPECT_FALSE(SavePoseInteractionAsset(bad, path));
    EXPECT_FALSE(std::filesystem::exists(path));
}

TEST(PoseInteractionAssetTest, ALoadRefusesAnotherKindAndLeavesTheOutputAlone) {
    const std::filesystem::path path = TestPath("ae_pose_interaction_wrong_kind.acast");
    std::filesystem::remove(path);
    AnimationLibraryAsset library;
    library.libraryId = "lib";
    ASSERT_TRUE(SaveAnimationLibraryAsset(library, path));
    PoseInteractionAsset out = MakeAsset();
    const PoseInteractionAsset before = out;
    EXPECT_FALSE(LoadPoseInteractionAsset(path, out));
    EXPECT_EQ(out, before);
    EXPECT_FALSE(LoadPoseInteractionAsset(TestPath("ae_pose_interaction_missing.asset"), out));
    std::filesystem::remove(path);
}

} // namespace AE::Asset::Tests
