// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "pose_takedown_asset.h"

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

PoseTakedownAsset MakeAsset() {
    return PoseTakedownAsset{"parkour", R"({"schemaVersion":1,"id":"parkour","inputs":[],"routes":[]})"};
}

} // namespace

TEST(PoseTakedownAssetTest, GenericAssetExtensionUsesTheEnvelopeKind) {
    const auto path = TestPath("pose_legacy_interaction_asset_tests_kind.asset");
    ASSERT_TRUE(SavePoseTakedownAsset(MakeAsset(), path));
    EXPECT_EQ(ExpectedAssetKindForPath(path), AssetKind::PoseTakedown);
    EXPECT_FALSE(ExpectedAssetKindForExtension("asset").has_value());
    EXPECT_TRUE(IsCookableNativeEnvelopeExtension(".ASSET"));
    EXPECT_FALSE(ExpectedAssetKindForExtension("aetakedown").has_value());
    EXPECT_FALSE(IsCookableNativeEnvelopeExtension(".AETAKEDOWN"));
    std::filesystem::remove(path);
}

TEST(PoseTakedownAssetTest, SaveThenLoadRoundTripsTheText) {
    const std::filesystem::path path = TestPath("ae_pose_takedown_round_trip.asset");
    std::filesystem::remove(path);
    const PoseTakedownAsset original = MakeAsset();
    ASSERT_TRUE(SavePoseTakedownAsset(original, path));
    PoseTakedownAsset reloaded;
    ASSERT_TRUE(LoadPoseTakedownAsset(path, reloaded));
    EXPECT_EQ(reloaded, original);
    std::filesystem::remove(path);
}

TEST(PoseTakedownAssetTest, ValidationRefusesWhatCannotBeStored) {
    const auto invalid = [](const auto& change) {
        PoseTakedownAsset asset = MakeAsset();
        change(asset);
        return !IsPoseTakedownAssetValid(asset);
    };
    EXPECT_FALSE(invalid([](PoseTakedownAsset&) {}));
    EXPECT_TRUE(invalid([](PoseTakedownAsset& a) { a.setId.clear(); }));
    EXPECT_TRUE(invalid([](PoseTakedownAsset& a) { a.setId = "bad id"; a.json = R"({"id":"bad id"})"; }));
    EXPECT_TRUE(invalid([](PoseTakedownAsset& a) { a.setId = std::string(kMaximumPoseTakedownIdBytes + 1U, 'x'); }));
    EXPECT_TRUE(invalid([](PoseTakedownAsset& a) { a.json.clear(); }));
    EXPECT_TRUE(invalid([](PoseTakedownAsset& a) { a.json = "not json"; }));
    EXPECT_TRUE(invalid([](PoseTakedownAsset& a) { a.json = "[]"; }));
    EXPECT_TRUE(invalid([](PoseTakedownAsset& a) { a.json = R"({"id":"other"})"; }));
    EXPECT_TRUE(invalid([](PoseTakedownAsset& a) { a.json = R"({"id":7})"; }));
}

TEST(PoseTakedownAssetTest, AnInvalidAssetIsNotWritten) {
    const std::filesystem::path path = TestPath("ae_pose_takedown_invalid.asset");
    std::filesystem::remove(path);
    PoseTakedownAsset bad = MakeAsset();
    bad.json = "nope";
    EXPECT_FALSE(SavePoseTakedownAsset(bad, path));
    EXPECT_FALSE(std::filesystem::exists(path));
}

TEST(PoseTakedownAssetTest, ALoadRefusesAnotherKindAndLeavesTheOutputAlone) {
    const std::filesystem::path path = TestPath("ae_pose_takedown_wrong_kind.acast");
    std::filesystem::remove(path);
    AnimationLibraryAsset library;
    library.libraryId = "lib";
    ASSERT_TRUE(SaveAnimationLibraryAsset(library, path));
    PoseTakedownAsset out = MakeAsset();
    const PoseTakedownAsset before = out;
    EXPECT_FALSE(LoadPoseTakedownAsset(path, out));
    EXPECT_EQ(out, before);
    EXPECT_FALSE(LoadPoseTakedownAsset(TestPath("ae_pose_takedown_missing.asset"), out));
    std::filesystem::remove(path);
}

} // namespace AE::Asset::Tests
