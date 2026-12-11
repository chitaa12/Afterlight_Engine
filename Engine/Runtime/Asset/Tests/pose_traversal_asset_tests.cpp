// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "pose_traversal_asset.h"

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

PoseTraversalAsset MakeAsset() {
    return PoseTraversalAsset{"parkour", R"({"schemaVersion":1,"id":"parkour","inputs":[],"routes":[]})"};
}

} // namespace

TEST(PoseTraversalAssetTest, ARegisteredExtensionMapsToItsKind) {
    EXPECT_EQ(ExpectedAssetKindForExtension("aetraversal"), AssetKind::PoseTraversal);
    EXPECT_TRUE(IsCookableNativeEnvelopeExtension(".AETRAVERSAL"));
    EXPECT_EQ(ClassifyImportSourceKindForExtension("aetraversal"), AssetImportSourceKind::PoseTraversalEnvelope);
    EXPECT_EQ(AssetImportSourceKindLabel(AssetImportSourceKind::PoseTraversalEnvelope), "poseTraversalEnvelope");
}

TEST(PoseTraversalAssetTest, SaveThenLoadRoundTripsTheText) {
    const std::filesystem::path path = TestPath("ae_pose_traversal_round_trip.asset");
    std::filesystem::remove(path);
    const PoseTraversalAsset original = MakeAsset();
    ASSERT_TRUE(SavePoseTraversalAsset(original, path));
    PoseTraversalAsset reloaded;
    ASSERT_TRUE(LoadPoseTraversalAsset(path, reloaded));
    EXPECT_EQ(reloaded, original);
    std::filesystem::remove(path);
}

TEST(PoseTraversalAssetTest, ValidationRefusesWhatCannotBeStored) {
    const auto invalid = [](const auto& change) {
        PoseTraversalAsset asset = MakeAsset();
        change(asset);
        return !IsPoseTraversalAssetValid(asset);
    };
    EXPECT_FALSE(invalid([](PoseTraversalAsset&) {}));
    EXPECT_TRUE(invalid([](PoseTraversalAsset& a) { a.rulesId.clear(); }));
    EXPECT_TRUE(invalid([](PoseTraversalAsset& a) { a.rulesId = "bad id"; a.json = R"({"id":"bad id"})"; }));
    EXPECT_TRUE(invalid([](PoseTraversalAsset& a) { a.rulesId = std::string(kMaximumPoseTraversalIdBytes + 1U, 'x'); }));
    EXPECT_TRUE(invalid([](PoseTraversalAsset& a) { a.json.clear(); }));
    EXPECT_TRUE(invalid([](PoseTraversalAsset& a) { a.json = "not json"; }));
    EXPECT_TRUE(invalid([](PoseTraversalAsset& a) { a.json = "[]"; }));
    EXPECT_TRUE(invalid([](PoseTraversalAsset& a) { a.json = R"({"id":"other"})"; }));
    EXPECT_TRUE(invalid([](PoseTraversalAsset& a) { a.json = R"({"id":7})"; }));
}

TEST(PoseTraversalAssetTest, AnInvalidAssetIsNotWritten) {
    const std::filesystem::path path = TestPath("ae_pose_traversal_invalid.asset");
    std::filesystem::remove(path);
    PoseTraversalAsset bad = MakeAsset();
    bad.json = "nope";
    EXPECT_FALSE(SavePoseTraversalAsset(bad, path));
    EXPECT_FALSE(std::filesystem::exists(path));
}

TEST(PoseTraversalAssetTest, ALoadRefusesAnotherKindAndLeavesTheOutputAlone) {
    const std::filesystem::path path = TestPath("ae_pose_traversal_wrong_kind.acast");
    std::filesystem::remove(path);
    AnimationLibraryAsset library;
    library.libraryId = "lib";
    ASSERT_TRUE(SaveAnimationLibraryAsset(library, path));
    PoseTraversalAsset out = MakeAsset();
    const PoseTraversalAsset before = out;
    EXPECT_FALSE(LoadPoseTraversalAsset(path, out));
    EXPECT_EQ(out, before);
    EXPECT_FALSE(LoadPoseTraversalAsset(TestPath("ae_pose_traversal_missing.asset"), out));
    std::filesystem::remove(path);
}

} // namespace AE::Asset::Tests
