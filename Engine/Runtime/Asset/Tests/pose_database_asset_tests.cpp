// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "pose_database_asset.h"

#include <filesystem>
#include <limits>
#include <string>

#include <gtest/gtest.h>

#include "Support/test_scratch.h"

#include "ae_file_envelope.h"
#include "asset_type_registry.h"
#include "animation_library_asset.h"

namespace AE::Asset::Tests {
namespace {

std::filesystem::path TestPath(const char* const name) {
    return ::AE::Tests::ScratchRoot() / name;
}

PoseDatabaseAsset MakeAsset() {
    PoseDatabaseAsset asset;
    asset.databaseId = "locomotion";
    asset.animationLibrary = AssetGuid{77U};
    asset.schemaJson = R"({"id":"s"})";
    asset.quantization = "float16";
    asset.index = "vp";
    asset.clipRules = {PoseDatabaseClipRule{AssetGuid{7U}, true, true, {"walk"}, {"env.wallDistance=0..1"}},
                       PoseDatabaseClipRule{AssetGuid{9U}, false, false, {}}};
    asset.movementCategories = {PoseDatabaseCategory{"walk", "speed=0..1; tags=walk"}, PoseDatabaseCategory{"slide", "param.sliding=1; tags=slide"}};
    asset.clipRules[0].mirrored = true;
    asset.clipRules[0].timeWarps = {0.5F, 2.0F};
    asset.mirrorAxis = "z";
    asset.mirrorPairs = {{"LeftHand", "RightHand"}, {"LeftFoot", "RightFoot"}};
    return asset;
}

} // namespace

TEST(PoseDatabaseAssetTest, GenericAssetExtensionUsesTheEnvelopeKind) {
    const auto path = TestPath("pose_database_asset_tests_kind.asset");
    ASSERT_TRUE(SavePoseDatabaseAsset(MakeAsset(), path));
    EXPECT_EQ(ExpectedAssetKindForPath(path), AssetKind::PoseDatabase);
    EXPECT_FALSE(ExpectedAssetKindForExtension("asset").has_value());
    EXPECT_TRUE(IsCookableNativeEnvelopeExtension(".ASSET"));
    EXPECT_FALSE(ExpectedAssetKindForExtension("aeposedb").has_value());
    EXPECT_FALSE(IsCookableNativeEnvelopeExtension(".AEPOSEDB"));
    std::filesystem::remove(path);
}

TEST(PoseDatabaseAssetTest, SaveThenLoadRoundTripsEverything) {
    const std::filesystem::path path = TestPath("ae_pose_database_round_trip.asset");
    std::filesystem::remove(path);
    const PoseDatabaseAsset original = MakeAsset();
    ASSERT_TRUE(SavePoseDatabaseAsset(original, path));
    PoseDatabaseAsset reloaded;
    ASSERT_TRUE(LoadPoseDatabaseAsset(path, reloaded));
    EXPECT_EQ(reloaded, original);
    std::filesystem::remove(path);
}

TEST(PoseDatabaseAssetTest, MovementCategoriesAreBounded) {
    PoseDatabaseAsset asset = MakeAsset();
    EXPECT_TRUE(IsPoseDatabaseAssetValid(asset));
    asset.movementCategories.push_back(PoseDatabaseCategory{"walk", "speed=1..2"});
    EXPECT_FALSE(IsPoseDatabaseAssetValid(asset)) << "an id twice";
    asset = MakeAsset();
    asset.movementCategories[0].text.clear();
    EXPECT_FALSE(IsPoseDatabaseAssetValid(asset)) << "no text";
    asset = MakeAsset();
    asset.movementCategories.assign(kMaximumPoseDatabaseCategories + 1U, PoseDatabaseCategory{"x", "speed=0..1"});
    EXPECT_FALSE(IsPoseDatabaseAssetValid(asset));
}

TEST(PoseDatabaseAssetTest, CopiesAndMirrorPairsAreBounded) {
    PoseDatabaseAsset asset = MakeAsset();
    EXPECT_TRUE(IsPoseDatabaseAssetValid(asset));
    asset.clipRules[0].timeWarps = {0.1F};
    EXPECT_FALSE(IsPoseDatabaseAssetValid(asset)) << "a speed under 0.25";
    asset.clipRules[0].timeWarps = {5.0F};
    EXPECT_FALSE(IsPoseDatabaseAssetValid(asset)) << "a speed over 4";
    asset.clipRules[0].timeWarps = {0.5F, 0.75F, 1.5F, 2.0F, 3.0F};
    EXPECT_FALSE(IsPoseDatabaseAssetValid(asset)) << "more than four copies";
    asset.clipRules[0].timeWarps = {std::numeric_limits<float>::quiet_NaN()};
    EXPECT_FALSE(IsPoseDatabaseAssetValid(asset)) << "not a number";
    asset = MakeAsset();
    asset.mirrorAxis = "y";
    EXPECT_FALSE(IsPoseDatabaseAssetValid(asset));
    asset = MakeAsset();
    asset.mirrorPairs.push_back({"", "RightArm"});
    EXPECT_FALSE(IsPoseDatabaseAssetValid(asset)) << "a joint with no name";
    asset = MakeAsset();
    asset.mirrorPairs.assign(kMaximumPoseDatabaseMirrorPairs + 1U, {"L", "R"});
    EXPECT_FALSE(IsPoseDatabaseAssetValid(asset)) << "too many pairs";
}

TEST(PoseDatabaseAssetTest, AFileWithNoCopiesLoadsAsBefore) {
    const std::filesystem::path path = TestPath("ae_pose_database_plain.asset");
    std::filesystem::remove(path);
    PoseDatabaseAsset plain = MakeAsset();
    plain.clipRules[0].mirrored = false;
    plain.clipRules[0].timeWarps.clear();
    plain.mirrorAxis = "x";
    plain.mirrorPairs.clear();
    ASSERT_TRUE(SavePoseDatabaseAsset(plain, path));
    PoseDatabaseAsset reloaded;
    ASSERT_TRUE(LoadPoseDatabaseAsset(path, reloaded));
    EXPECT_EQ(reloaded, plain);
    EXPECT_FALSE(reloaded.clipRules[0].mirrored);
    std::filesystem::remove(path);
}

TEST(PoseDatabaseAssetTest, AFreshDatabaseIsValid) {
    PoseDatabaseAsset fresh;
    fresh.databaseId = "new";
    EXPECT_TRUE(IsPoseDatabaseAssetValid(fresh));
}

TEST(PoseDatabaseAssetTest, ValidationRefusesWhatCannotBeStored) {
    const auto invalid = [](const auto& change) {
        PoseDatabaseAsset asset = MakeAsset();
        change(asset);
        return !IsPoseDatabaseAssetValid(asset);
    };
    EXPECT_TRUE(invalid([](PoseDatabaseAsset& a) { a.databaseId.clear(); }));
    EXPECT_TRUE(invalid([](PoseDatabaseAsset& a) { a.databaseId = std::string(129U, 'x'); }));
    EXPECT_TRUE(invalid([](PoseDatabaseAsset& a) { a.quantization = "double"; }));
    EXPECT_TRUE(invalid([](PoseDatabaseAsset& a) { a.index = "hnsw"; }));
    EXPECT_TRUE(invalid([](PoseDatabaseAsset& a) { a.schemaJson = std::string(kMaximumPoseDatabaseSchemaBytes + 1U, 'x'); }));
    EXPECT_TRUE(invalid([](PoseDatabaseAsset& a) { a.clipRules[1].clip = a.clipRules[0].clip; }));
    EXPECT_TRUE(invalid([](PoseDatabaseAsset& a) { a.clipRules[0].clip = kInvalidAssetGuid; }));
    EXPECT_TRUE(invalid([](PoseDatabaseAsset& a) { a.clipRules[0].tags = {""}; }));
    EXPECT_TRUE(invalid([](PoseDatabaseAsset& a) { a.clipRules[0].tags.assign(kMaximumPoseDatabaseTags + 1U, "t"); }));
    EXPECT_TRUE(invalid([](PoseDatabaseAsset& a) { a.clipRules[0].requirements = {""}; }));
    EXPECT_TRUE(invalid([](PoseDatabaseAsset& a) {
        a.clipRules[0].requirements.assign(kMaximumPoseDatabaseRequirements + 1U, "env.slope=0..5");
    }));
}

TEST(PoseDatabaseAssetTest, AnInvalidAssetIsNotWritten) {
    const std::filesystem::path path = TestPath("ae_pose_database_invalid.asset");
    std::filesystem::remove(path);
    PoseDatabaseAsset bad = MakeAsset();
    bad.index = "nope";
    EXPECT_FALSE(SavePoseDatabaseAsset(bad, path));
    EXPECT_FALSE(std::filesystem::exists(path));
}

TEST(PoseDatabaseAssetTest, ALoadRefusesAnotherKindAndLeavesTheOutputAlone) {
    const std::filesystem::path path = TestPath("ae_pose_database_wrong_kind.acast");
    std::filesystem::remove(path);
    AnimationLibraryAsset library;
    library.libraryId = "lib";
    ASSERT_TRUE(SaveAnimationLibraryAsset(library, path));
    PoseDatabaseAsset out = MakeAsset();
    const PoseDatabaseAsset before = out;
    EXPECT_FALSE(LoadPoseDatabaseAsset(path, out));
    EXPECT_EQ(out, before);
    EXPECT_FALSE(LoadPoseDatabaseAsset(TestPath("ae_pose_database_missing.asset"), out));
    std::filesystem::remove(path);
}

} // namespace AE::Asset::Tests
