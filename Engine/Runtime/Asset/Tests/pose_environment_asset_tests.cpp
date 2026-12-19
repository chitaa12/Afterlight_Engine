// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "pose_environment_asset.h"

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

PoseEnvironmentAsset MakeAsset() {
    return PoseEnvironmentAsset{"parkour", R"({"schemaVersion":1,"id":"parkour","inputs":[],"routes":[]})"};
}

} // namespace

TEST(PoseEnvironmentAssetTest, GenericAssetExtensionUsesTheEnvelopeKind) {
    const auto path = TestPath("pose_environment_asset_tests_kind.asset");
    ASSERT_TRUE(SavePoseEnvironmentAsset(MakeAsset(), path));
    EXPECT_EQ(ExpectedAssetKindForPath(path), AssetKind::PoseEnvironment);
    EXPECT_FALSE(ExpectedAssetKindForExtension("asset").has_value());
    EXPECT_TRUE(IsCookableNativeEnvelopeExtension(".ASSET"));
    EXPECT_FALSE(ExpectedAssetKindForExtension("aeenvironment").has_value());
    EXPECT_FALSE(IsCookableNativeEnvelopeExtension(".AEENVIRONMENT"));
    std::filesystem::remove(path);
}

TEST(PoseEnvironmentAssetTest, SaveThenLoadRoundTripsTheText) {
    const std::filesystem::path path = TestPath("ae_pose_environment_round_trip.asset");
    std::filesystem::remove(path);
    const PoseEnvironmentAsset original = MakeAsset();
    ASSERT_TRUE(SavePoseEnvironmentAsset(original, path));
    PoseEnvironmentAsset reloaded;
    ASSERT_TRUE(LoadPoseEnvironmentAsset(path, reloaded));
    EXPECT_EQ(reloaded, original);
    std::filesystem::remove(path);
}

TEST(PoseEnvironmentAssetTest, ValidationRefusesWhatCannotBeStored) {
    const auto invalid = [](const auto& change) {
        PoseEnvironmentAsset asset = MakeAsset();
        change(asset);
        return !IsPoseEnvironmentAssetValid(asset);
    };
    EXPECT_FALSE(invalid([](PoseEnvironmentAsset&) {}));
    EXPECT_TRUE(invalid([](PoseEnvironmentAsset& a) { a.profileId.clear(); }));
    EXPECT_TRUE(invalid([](PoseEnvironmentAsset& a) { a.profileId = "bad id"; a.json = R"({"id":"bad id"})"; }));
    EXPECT_TRUE(invalid([](PoseEnvironmentAsset& a) { a.profileId = std::string(kMaximumPoseEnvironmentIdBytes + 1U, 'x'); }));
    EXPECT_TRUE(invalid([](PoseEnvironmentAsset& a) { a.json.clear(); }));
    EXPECT_TRUE(invalid([](PoseEnvironmentAsset& a) { a.json = "not json"; }));
    EXPECT_TRUE(invalid([](PoseEnvironmentAsset& a) { a.json = "[]"; }));
    EXPECT_TRUE(invalid([](PoseEnvironmentAsset& a) { a.json = R"({"id":"other"})"; }));
    EXPECT_TRUE(invalid([](PoseEnvironmentAsset& a) { a.json = R"({"id":7})"; }));
}

TEST(PoseEnvironmentAssetTest, AnInvalidAssetIsNotWritten) {
    const std::filesystem::path path = TestPath("ae_pose_environment_invalid.asset");
    std::filesystem::remove(path);
    PoseEnvironmentAsset bad = MakeAsset();
    bad.json = "nope";
    EXPECT_FALSE(SavePoseEnvironmentAsset(bad, path));
    EXPECT_FALSE(std::filesystem::exists(path));
}

TEST(PoseEnvironmentAssetTest, ALoadRefusesAnotherKindAndLeavesTheOutputAlone) {
    const std::filesystem::path path = TestPath("ae_pose_environment_wrong_kind.acast");
    std::filesystem::remove(path);
    AnimationLibraryAsset library;
    library.libraryId = "lib";
    ASSERT_TRUE(SaveAnimationLibraryAsset(library, path));
    PoseEnvironmentAsset out = MakeAsset();
    const PoseEnvironmentAsset before = out;
    EXPECT_FALSE(LoadPoseEnvironmentAsset(path, out));
    EXPECT_EQ(out, before);
    EXPECT_FALSE(LoadPoseEnvironmentAsset(TestPath("ae_pose_environment_missing.asset"), out));
    std::filesystem::remove(path);
}

} // namespace AE::Asset::Tests
