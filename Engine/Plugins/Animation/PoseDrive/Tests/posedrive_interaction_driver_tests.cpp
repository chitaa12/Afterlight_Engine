// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "posedrive_fake_character_world.h"
#include "posedrive_takedown_driver.h"

#include <algorithm>
#include <map>
#include <string>
#include <vector>

#include <gtest/gtest.h>

namespace AE::PoseDrive {
namespace {

std::shared_ptr<const TakedownSet> MakeSet() {
    auto set = std::make_shared<TakedownSet>();
    set->id = "silent";
    TakedownRow row;
    row.id = "rear";
    row.attacker = "actor";
    row.victim = "target";
    row.pair.id = "rear";
    row.pair.leader = "actor";
    row.pair.roles = {InteractionRole{"actor", "strike", PlanarPose{{0.0F, 0.0F, 1.0F}, 0.0F}, {}},
                      InteractionRole{"target", "fall", PlanarPose{}, {}}};
    row.anchor = AnchorSide::Victim;
    row.toleranceGround = 0.2F;
    row.toleranceTurn = 0.3F;
    row.exit.attacker = Handoff{HandoffKind::Release, {}, 0.3F, {}};
    row.exit.victim = Handoff{HandoffKind::Clip, "slump", 0.2F, {}};
    row.interrupted.victim = Handoff{HandoffKind::Ragdoll, {}, 0.1F, {0.0F, 1.0F, 3.0F}};
    set->rows = {row};
    return set;
}

bool Durations(const std::string& clip, double& seconds) {
    if (clip == "strike") {
        seconds = 2.0;
        return true;
    }
    if (clip == "fall") {
        seconds = 3.0;
        return true;
    }
    return false;
}

struct Rig final {
    std::shared_ptr<FakeCharacterWorld> world = std::make_shared<FakeCharacterWorld>();
    std::shared_ptr<TakedownDriver> driver;
    double now = 0.0;
    Rig() {
        world->poses["ann"] = PlanarPose{{0.0F, 0.0F, 2.0F}, 0.0F};
        world->poses["bo"] = PlanarPose{{0.0F, 0.0F, 5.0F}, 0.0F};
        auto started = TakedownDriver::Start(MakeSet(), 0U, "ann", "bo", Durations, world, 0.0);
        EXPECT_EQ(started.problem, "");
        driver = started.driver;
    }
    DriverReport Frame(const double dt) {
        now += dt;
        world->Advance(dt);
        return driver->Update(now);
    }
    /// Runs until the clips begin.
    void ToPlaying() {
        for (int i = 0; i < 200 && driver->State() != FlowState::Playing; ++i) {
            static_cast<void>(Frame(0.05));
        }
        ASSERT_EQ(driver->State(), FlowState::Playing);
    }
};

TEST(TakedownDriverTest, RefusesWhatCannotStart) {
    auto world = std::make_shared<FakeCharacterWorld>();
    world->poses["ann"] = PlanarPose{};
    EXPECT_NE(TakedownDriver::Start(MakeSet(), 0U, "ann", "bo", Durations, world, 0.0).problem.find("victim"), std::string::npos) << "bo is not there";
    EXPECT_NE(TakedownDriver::Start(MakeSet(), 0U, "zed", "ann", Durations, world, 0.0).problem.find("attacker"), std::string::npos);
    world->poses["bo"] = PlanarPose{};
    EXPECT_NE(TakedownDriver::Start(MakeSet(), 7U, "ann", "bo", Durations, world, 0.0).problem, "") << "no such row";
    EXPECT_NE(TakedownDriver::Start(MakeSet(), 0U, "ann", "bo", Durations, nullptr, 0.0).problem, "");
    EXPECT_EQ(TakedownDriver::Start(MakeSet(), 0U, "ann", "bo", Durations, world, 0.0).problem, "");
}

TEST(TakedownDriverTest, TheAttackerIsBroughtToItsPlaceAndTheVictimIsLeftAlone) {
    Rig rig;
    const PlanarPose victimBefore = rig.world->poses["bo"];
    const DriverReport first = rig.Frame(0.05);
    EXPECT_EQ(first.state, FlowState::Approaching);
    EXPECT_FALSE(first.finished);
    EXPECT_TRUE(rig.world->played.empty());
    EXPECT_GT(rig.world->places, 0);
    EXPECT_EQ(rig.world->poses["bo"], victimBefore);
    rig.ToPlaying();
    const PlanarPose& attacker = rig.world->poses["ann"];
    EXPECT_NEAR(attacker.position.z, 4.0F, 0.25F) << "1 m behind the victim, as the row says";
}

TEST(TakedownDriverTest, BothCharactersPlayTheirClipOfTheRowWithNoClipOfTheirOwn) {
    Rig rig;
    rig.ToPlaying();
    ASSERT_GE(rig.world->played.size(), 2U);
    const auto played = [&](const std::string& who) {
        return std::ranges::find_if(rig.world->played, [&](const FakeCharacterWorld::Played& p) { return p.character == who; });
    };
    ASSERT_NE(played("ann"), rig.world->played.end());
    ASSERT_NE(played("bo"), rig.world->played.end());
    EXPECT_EQ(played("ann")->clip, "strike");
    EXPECT_EQ(played("bo")->clip, "fall") << "the victim plays the clip the row gives its role";
    EXPECT_NEAR(played("ann")->time, played("bo")->time, 1e-6) << "both begin together";
    EXPECT_GT(played("ann")->fade, 0.0F);
}

TEST(TakedownDriverTest, TheRootsFollowTheRowWhileTheClipsPlay) {
    Rig rig;
    rig.ToPlaying();
    const int placesBefore = rig.world->places;
    static_cast<void>(rig.Frame(0.1));
    EXPECT_EQ(rig.world->places, placesBefore + 2) << "each character is placed every frame the clips play";
}

TEST(TakedownDriverTest, WhenEveryClipHasPlayedTheRowsExitHandoffsAreApplied) {
    Rig rig;
    rig.ToPlaying();
    DriverReport report;
    for (int i = 0; i < 200 && !report.finished; ++i) {
        report = rig.Frame(0.1);
    }
    ASSERT_TRUE(report.finished);
    EXPECT_EQ(report.state, FlowState::Finished);
    EXPECT_TRUE(rig.driver->Finished());
    ASSERT_FALSE(rig.world->released.empty());
    EXPECT_EQ(rig.world->released.back().first, "ann");
    EXPECT_FLOAT_EQ(rig.world->released.back().second, 0.3F);
    const auto slump = std::ranges::find_if(rig.world->played, [](const FakeCharacterWorld::Played& p) { return p.clip == "slump"; });
    ASSERT_NE(slump, rig.world->played.end()) << "the victim's exit is another clip";
    EXPECT_EQ(slump->character, "bo");
    EXPECT_FLOAT_EQ(slump->fade, 0.2F);
    // Nothing more happens, and it says the same.
    const std::size_t playedBefore = rig.world->played.size();
    const DriverReport later = rig.Frame(0.1);
    EXPECT_TRUE(later.finished);
    EXPECT_EQ(later.state, FlowState::Finished);
    EXPECT_EQ(rig.world->played.size(), playedBefore);
}

TEST(TakedownDriverTest, AnInterruptionLetsTheVictimGoToTheRagdollWhenTheWorldHasOne) {
    Rig rig;
    rig.world->ragdollAvailable = true;
    rig.ToPlaying();
    rig.driver->Interrupt("hit");
    const DriverReport report = rig.Frame(0.05);
    ASSERT_TRUE(report.finished);
    EXPECT_EQ(report.state, FlowState::Interrupted);
    EXPECT_EQ(report.reason, "hit");
    ASSERT_EQ(rig.world->ragdolled.size(), 1U);
    EXPECT_EQ(rig.world->ragdolled[0].first, "bo");
    EXPECT_NEAR(rig.world->ragdolled[0].second.y, 1.0F, 1e-4F);
    EXPECT_TRUE(report.ragdollUnavailable.empty());
}

TEST(TakedownDriverTest, WithoutARagdollTheVictimIsReleasedAndTheReportSaysSo) {
    Rig rig;
    rig.ToPlaying();
    rig.driver->Interrupt("hit");
    const DriverReport report = rig.Frame(0.05);
    ASSERT_TRUE(report.finished);
    EXPECT_TRUE(rig.world->ragdolled.empty());
    ASSERT_EQ(report.ragdollUnavailable.size(), 1U);
    EXPECT_EQ(report.ragdollUnavailable[0], "bo");
    const auto released = std::ranges::find_if(rig.world->released, [](const auto& r) { return r.first == "bo"; });
    EXPECT_NE(released, rig.world->released.end()) << "the clip is let go all the same";
}

TEST(TakedownDriverTest, ACharacterThatIsGoneEndsTheTakedown) {
    Rig rig;
    rig.ToPlaying();
    rig.world->poses.erase("bo");
    const DriverReport report = rig.Frame(0.05);
    EXPECT_TRUE(report.finished);
    EXPECT_NE(report.state, FlowState::Playing);
}

TEST(TakedownDriverTest, AnApproachThatNeverArrivesIsGivenUpAndBothAreLetGo) {
    Rig rig;
    rig.world->refusePlacing = true; // the attacker cannot be brought
    DriverReport report;
    for (int i = 0; i < 200 && !report.finished; ++i) {
        report = rig.Frame(0.05);
    }
    ASSERT_TRUE(report.finished);
    EXPECT_EQ(report.state, FlowState::Aborted);
    EXPECT_FALSE(report.refused.empty() && rig.world->played.size() > 0U);
}

TEST(TakedownDriverTest, WhatTheWorldRefusesIsReportedOnce) {
    Rig rig;
    rig.world->unplayable = "fall";
    std::vector<std::string> refused;
    for (int i = 0; i < 100 && rig.driver->State() != FlowState::Finished; ++i) {
        const DriverReport report = rig.Frame(0.05);
        refused.insert(refused.end(), report.refused.begin(), report.refused.end());
        if (report.finished) {
            break;
        }
    }
    const auto count = std::ranges::count_if(refused, [](const std::string& r) { return r.find("fall") != std::string::npos; });
    EXPECT_EQ(count, 1) << "the same refusal is not repeated every frame";
}

TEST(TakedownDriverTest, InterruptingAfterTheEndChangesNothing) {
    Rig rig;
    rig.ToPlaying();
    DriverReport report;
    for (int i = 0; i < 200 && !report.finished; ++i) {
        report = rig.Frame(0.1);
    }
    ASSERT_EQ(report.state, FlowState::Finished);
    rig.driver->Interrupt("late");
    const DriverReport later = rig.Frame(0.1);
    EXPECT_EQ(later.state, FlowState::Finished);
}

} // namespace
} // namespace AE::PoseDrive
