// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "../Modules/Library/Internal/posedrive_replay_costs.h"

#include <limits>

#include <gtest/gtest.h>

namespace AE::PoseDrive {
namespace {

TEST(PoseDriveReplayInspector, UsesTheRecordedScoreOfTheSelectedDatabaseRow) {
    PoseSearchTraceFrame frame{};
    frame.continuing = {4, 101U, "Walk", 0.2F};
    frame.candidate = {18, 202U, "Sprint", 0.1F};
    frame.continuingCost = 0.9F;
    frame.candidateCost = 0.2F;

    frame.selected = frame.continuing;
    EXPECT_EQ(SelectedReplayCost(frame), 0.9F);
    frame.selected = frame.candidate;
    EXPECT_EQ(SelectedReplayCost(frame), 0.2F);
    frame.selected.row = 19; // most pose assets have many candidates with the same clip ID
    EXPECT_FALSE(SelectedReplayCost(frame));
    frame.selected = frame.candidate;
    frame.selected.clip = 101U;
    EXPECT_FALSE(SelectedReplayCost(frame));
}

TEST(PoseDriveReplayInspector, KeepsMissingAndAmbiguousScoresDistinctFromZero) {
    PoseSearchTraceFrame frame{};
    frame.continuing = frame.candidate = frame.selected = {6, 101U, "Walk", 0.2F};
    frame.candidateCost = -1.0F;
    frame.continuingCost = 0.0F;
    EXPECT_EQ(SelectedReplayCost(frame), 0.0F);
    frame.candidateCost = 2.0F;
    EXPECT_FALSE(SelectedReplayCost(frame));
    frame.continuingCost = std::numeric_limits<float>::infinity();
    EXPECT_EQ(SelectedReplayCost(frame), 2.0F);
    EXPECT_FALSE(ReplayCostDelta(-1.0F, 0.0F));
    EXPECT_FALSE(ReplayCostDelta(1.0F, std::numeric_limits<float>::quiet_NaN()));
    EXPECT_EQ(ReplayCostDelta(1.0F, 1.0F), 0.0F);
}

TEST(PoseDriveReplayInspector, FindsTheLargestMeasuredChannelGapWithoutInferringAMissingSide) {
    PoseSearchTraceFrame frame{};
    frame.channelCosts = {{"unmeasured", -1.0F, 100.0F}, {"facing", 0.25F, 1.25F},
                          {"velocity", 8.0F, 2.0F}, {"position", 0.0F, 0.0F}};
    const auto gap = LargestReplayChannelGap(frame);
    ASSERT_TRUE(gap);
    EXPECT_EQ(gap->channelIndex, 2U);
    EXPECT_FLOAT_EQ(gap->delta, -6.0F);

    frame.channelCosts = {{"missing", -1.0F, 5.0F}, {"equal", 0.5F, 0.5F}};
    EXPECT_FALSE(LargestReplayChannelGap(frame));
}

TEST(PoseDriveReplayInspector, KeepsTinyAndLargeMeasuredValuesLegibleWithoutRoundingThemToZero) {
    EXPECT_EQ(CompactReplayNumber(std::nullopt), "—");
    EXPECT_EQ(CompactReplayNumber(0.0F, true), "0");
    EXPECT_EQ(CompactReplayNumber(0.00003F, true), "+3e-5");
    EXPECT_EQ(CompactReplayNumber(-0.00003F, true), "-3e-5");
    EXPECT_EQ(CompactReplayNumber(600000.0F), "6e5");
    EXPECT_EQ(CompactReplayNumber(-77.12F, true), "-77");
    EXPECT_EQ(CompactReplayNumber(0.123F), "0.12");
    EXPECT_EQ(ReplayScoreText(77.657F, true), "77.657");
    EXPECT_EQ(ReplayScoreText(1.3316e-12F, true), "1e-12");
    EXPECT_EQ(ReplayScoreText(1.3316e-12F), "1.3316e-12");
    EXPECT_EQ(ReplayScoreText(std::nullopt, true), "—");
}

} // namespace
} // namespace AE::PoseDrive
