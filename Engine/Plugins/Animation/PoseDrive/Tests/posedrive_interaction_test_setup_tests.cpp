// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "posedrive_interaction_test_setup.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>

#include <gtest/gtest.h>

namespace AE::PoseDrive {
namespace {

namespace fs = std::filesystem;

class InteractionTestSetupTest : public testing::Test {
protected:
    void SetUp() override {
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        project = fs::temp_directory_path() / ("posedrive-preview-" + std::to_string(stamp));
        ASSERT_TRUE(fs::create_directories(project / "Content"));
        settings = InteractionTestSetupPath(project / "Content", 1004U);
    }
    void TearDown() override {
        std::error_code unused;
        fs::remove_all(project, unused);
    }
    fs::path project;
    fs::path settings;
};

TEST_F(InteractionTestSetupTest, SavesAndReopensTheTestOffsetsAndNumbersWithoutChangingTheAsset) {
    const auto asset = project / "Content" / "Pair.asset";
    std::ofstream(asset, std::ios::binary) << "initial authored bytes";
    EXPECT_FALSE(LoadInteractionTestSetup(settings));
    EXPECT_EQ(settings, project / "Saved" / "PoseDrive" / "InteractionTests" / "1004.json");

    InteractionTestSetup changed;
    changed.leader = {Math::Vector3{-2.75F, 0.0F, 0.81250006F}, 0.7F};
    changed.distance = 3.62F;
    changed.bearing = 1.31F;
    changed.facing = -2.6F;
    changed.graphNumbers = {{"env.slope", -0.813274059039}, {"terrain.type", 2.0}};
    ASSERT_TRUE(SaveInteractionTestSetup(settings, changed));
    EXPECT_FALSE(fs::exists(asset.string() + ".json"));

    const auto renamed = project / "Content" / "RenamedPair.asset";
    fs::rename(asset, renamed);  // The editor leaves the same GUID registered after its Rename.
    std::ifstream authored(renamed, std::ios::binary);
    const std::string body{std::istreambuf_iterator<char>(authored), {}};
    EXPECT_EQ(body, "initial authored bytes");
    const auto reopened = LoadInteractionTestSetup(InteractionTestSetupPath(project / "Content" / "", 1004U));
    ASSERT_TRUE(reopened);
    EXPECT_EQ(*reopened, changed);
    EXPECT_EQ(reopened->PartnerPose(), changed.PartnerPose());
    EXPECT_NE(reopened->PartnerPose(), reopened->leader);
    EXPECT_FALSE(LoadInteractionTestSetup(InteractionTestSetupPath(project / "Content", 1005U)));
}

TEST_F(InteractionTestSetupTest, ANewSaveReplacesTheOldValuesAndSkipsLeftoverStagingDirectories) {
    InteractionTestSetup first;
    first.distance = 2.0F;
    ASSERT_TRUE(SaveInteractionTestSetup(settings, first));
    auto staging = settings;
    staging += ".saving-0";
    ASSERT_TRUE(fs::create_directory(staging));

    InteractionTestSetup second;
    second.distance = 4.0F;
    second.graphNumbers = {{"test", 3.0}};
    ASSERT_TRUE(SaveInteractionTestSetup(settings, second));
    EXPECT_EQ(LoadInteractionTestSetup(settings), second);
    EXPECT_TRUE(fs::is_directory(staging));
}

TEST_F(InteractionTestSetupTest, FailedWriteCannotReplaceThePreviouslySavedSetup) {
    InteractionTestSetup first;
    first.distance = 1.6F;
    ASSERT_TRUE(SaveInteractionTestSetup(settings, first));

    InteractionTestSetup invalid = first;
    invalid.graphNumbers = {{"bad_value", std::numeric_limits<double>::infinity()}};
    EXPECT_FALSE(SaveInteractionTestSetup(settings, invalid));
    EXPECT_EQ(LoadInteractionTestSetup(settings), first);
    for (int i = 0; i < 16; ++i) {
        auto staging = settings;
        staging += ".saving-" + std::to_string(i);
        ASSERT_TRUE(fs::create_directory(staging));
    }
    InteractionTestSetup second = first;
    second.distance = 2.0F;
    EXPECT_FALSE(SaveInteractionTestSetup(settings, second));
    EXPECT_EQ(LoadInteractionTestSetup(settings), first);
    EXPECT_TRUE(InteractionTestSetupPath(project / "Content", 0U).empty());
}

TEST_F(InteractionTestSetupTest, InvalidJsonAndUnknownVersionsDoNotBreakOpening) {
    ASSERT_TRUE(fs::create_directories(settings.parent_path()));
    std::ofstream(settings) << "{";
    EXPECT_FALSE(LoadInteractionTestSetup(settings));
    std::ofstream(settings) << R"({"version":9,"leader":{},"partner":{},"graphNumbers":{}})";
    EXPECT_FALSE(LoadInteractionTestSetup(settings));
    std::ofstream(settings) << R"({
        "version":1,"leader":{"x":0,"z":0,"yaw":0},
        "partner":{"distance":12,"bearing":0,"facing":0},"graphNumbers":{}
    })";
    EXPECT_FALSE(LoadInteractionTestSetup(settings));
}

} // namespace
} // namespace AE::PoseDrive
