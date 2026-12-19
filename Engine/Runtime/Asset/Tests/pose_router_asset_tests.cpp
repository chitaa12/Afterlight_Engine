// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "pose_router_asset.h"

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

PoseRouterAsset MakeAsset() {
    return PoseRouterAsset{"locomotion", R"({"schemaVersion":1,"id":"locomotion","inputs":[],"routes":[]})"};
}

} // namespace

TEST(PoseRouterAssetTest, GenericAssetExtensionUsesTheEnvelopeKind) {
    const auto path = TestPath("pose_router_asset_tests_kind.asset");
    ASSERT_TRUE(SavePoseRouterAsset(MakeAsset(), path));
    EXPECT_EQ(ExpectedAssetKindForPath(path), AssetKind::PoseRouter);
    EXPECT_FALSE(ExpectedAssetKindForExtension("asset").has_value());
    EXPECT_TRUE(IsCookableNativeEnvelopeExtension(".ASSET"));
    EXPECT_FALSE(ExpectedAssetKindForExtension("aeposerouter").has_value());
    EXPECT_FALSE(IsCookableNativeEnvelopeExtension(".AEPOSEROUTER"));
    std::filesystem::remove(path);
}

TEST(PoseRouterAssetTest, SaveThenLoadRoundTripsTheText) {
    const std::filesystem::path path = TestPath("ae_pose_router_round_trip.asset");
    std::filesystem::remove(path);
    const PoseRouterAsset original = MakeAsset();
    ASSERT_TRUE(SavePoseRouterAsset(original, path));
    PoseRouterAsset reloaded;
    ASSERT_TRUE(LoadPoseRouterAsset(path, reloaded));
    EXPECT_EQ(reloaded, original);
    std::filesystem::remove(path);
}

TEST(PoseRouterAssetTest, ValidationRefusesWhatCannotBeStored) {
    const auto invalid = [](const auto& change) {
        PoseRouterAsset asset = MakeAsset();
        change(asset);
        return !IsPoseRouterAssetValid(asset);
    };
    EXPECT_FALSE(invalid([](PoseRouterAsset&) {}));
    EXPECT_TRUE(invalid([](PoseRouterAsset& a) { a.routerId.clear(); }));
    EXPECT_TRUE(invalid([](PoseRouterAsset& a) { a.routerId = "bad id"; a.json = R"({"id":"bad id"})"; }));
    EXPECT_TRUE(invalid([](PoseRouterAsset& a) { a.routerId = std::string(kMaximumPoseRouterIdBytes + 1U, 'x'); }));
    EXPECT_TRUE(invalid([](PoseRouterAsset& a) { a.json.clear(); }));
    EXPECT_TRUE(invalid([](PoseRouterAsset& a) { a.json = "not json"; }));
    EXPECT_TRUE(invalid([](PoseRouterAsset& a) { a.json = "[]"; }));
    EXPECT_TRUE(invalid([](PoseRouterAsset& a) { a.json = R"({"id":"other"})"; }));
    EXPECT_TRUE(invalid([](PoseRouterAsset& a) { a.json = R"({"id":7})"; }));
}

TEST(PoseRouterAssetTest, AnInvalidAssetIsNotWritten) {
    const std::filesystem::path path = TestPath("ae_pose_router_invalid.asset");
    std::filesystem::remove(path);
    PoseRouterAsset bad = MakeAsset();
    bad.json = "nope";
    EXPECT_FALSE(SavePoseRouterAsset(bad, path));
    EXPECT_FALSE(std::filesystem::exists(path));
}

TEST(PoseRouterAssetTest, ALoadRefusesAnotherKindAndLeavesTheOutputAlone) {
    const std::filesystem::path path = TestPath("ae_pose_router_wrong_kind.acast");
    std::filesystem::remove(path);
    AnimationLibraryAsset library;
    library.libraryId = "lib";
    ASSERT_TRUE(SaveAnimationLibraryAsset(library, path));
    PoseRouterAsset out = MakeAsset();
    const PoseRouterAsset before = out;
    EXPECT_FALSE(LoadPoseRouterAsset(path, out));
    EXPECT_EQ(out, before);
    EXPECT_FALSE(LoadPoseRouterAsset(TestPath("ae_pose_router_missing.asset"), out));
    std::filesystem::remove(path);
}

} // namespace AE::Asset::Tests
