// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "posedrive_fake_character_world.h"
#include "posedrive_takedown_sessions.h"

#include <algorithm>
#include <string>

#include <gtest/gtest.h>

namespace AE::PoseDrive {
namespace {

TakedownRow MakeRow(const std::string& id, const float anchorZ, std::vector<TraversalCondition> start = {}) {
    TakedownRow row;
    row.id = id;
    row.attacker = "actor";
    row.victim = "target";
    row.pair.id = id;
    row.pair.leader = "actor";
    row.pair.roles = {InteractionRole{"actor", "strike", PlanarPose{{0.0F, 0.0F, anchorZ}, 0.0F}, {}},
                      InteractionRole{"target", "fall", PlanarPose{}, {}}};
    row.pair.start = std::move(start);
    row.anchor = AnchorSide::Victim;
    row.toleranceGround = 0.2F;
    row.toleranceTurn = 0.3F;
    return row;
}

TraversalCondition Range(const std::string& name, const double min, const double max) {
    TraversalCondition condition;
    condition.name = name;
    condition.hasMin = condition.hasMax = true;
    condition.min = min;
    condition.max = max;
    return condition;
}

std::shared_ptr<const TakedownSet> MakeSet() {
    auto set = std::make_shared<TakedownSet>();
    set->id = "silent";
    // "near" fits a victim up to 3 m away, "far" one 3 to 8 m away.
    set->rows = {MakeRow("near", 1.0F, {Range("partner.distance", 0.0, 3.0)}), MakeRow("far", 1.0F, {Range("partner.distance", 3.0, 8.0)})};
    return set;
}

struct Rig final {
    std::shared_ptr<FakeCharacterWorld> world = std::make_shared<FakeCharacterWorld>();
    std::unique_ptr<TakedownSessions> sessions;
    Rig() {
        world->poses["ann"] = PlanarPose{{0.0F, 0.0F, 0.0F}, 0.0F};
        world->poses["bo"] = PlanarPose{{0.0F, 0.0F, 6.0F}, 0.0F};
        world->poses["cy"] = PlanarPose{{4.0F, 0.0F, 6.0F}, 0.0F};
        SessionDependencies deps;
        deps.findSet = [](const std::string& id) -> std::shared_ptr<const TakedownSet> { return id == "silent" ? MakeSet() : nullptr; };
        deps.clipDuration = [](const std::string& clip, double& seconds) {
            seconds = clip == "strike" ? 1.0 : 1.5;
            return clip == "strike" || clip == "fall";
        };
        deps.world = world;
        sessions = std::make_unique<TakedownSessions>(deps);
    }
    void Run(const double seconds) {
        for (double t = 0.0; t < seconds; t += 0.05) {
            world->Advance(0.05);
            sessions->Update(0.05);
        }
    }
};

TEST(TakedownSessionsTest, WithNoRowNamedTheBestOneThatFitsWhereTheyStandPlays) {
    Rig rig;
    const SessionStart far = rig.sessions->Start({"silent", "", "ann", "bo"});
    ASSERT_EQ(far.problem, "");
    EXPECT_NE(far.id, 0U);
    EXPECT_EQ(far.row, "far") << "the victim is 6 m away";
    rig.world->poses["ann"] = PlanarPose{{0.0F, 0.0F, 4.0F}, 0.0F};
    Rig closer;
    closer.world->poses["bo"] = PlanarPose{{0.0F, 0.0F, 2.0F}, 0.0F};
    EXPECT_EQ(closer.sessions->Start({"silent", "", "ann", "bo"}).row, "near");
}

TEST(TakedownSessionsTest, ANamedRowIsPlayedWhateverFits) {
    Rig rig;
    const SessionStart start = rig.sessions->Start({"silent", "near", "ann", "bo"});
    ASSERT_EQ(start.problem, "");
    EXPECT_EQ(start.row, "near");
    const std::optional<SessionInfo> info = rig.sessions->Info(start.id);
    ASSERT_TRUE(info.has_value());
    EXPECT_EQ(info->set, "silent");
    EXPECT_EQ(info->attacker, "ann");
    EXPECT_FALSE(info->finished);
}

TEST(TakedownSessionsTest, RefusesWhatCannotStartAndSaysWhy) {
    Rig rig;
    const auto problem = [&](const StartRequest& request) { return rig.sessions->Start(request).problem; };
    EXPECT_NE(problem({"silent", "", "ann", "ann"}).find("two different"), std::string::npos);
    EXPECT_NE(problem({"silent", "", "", "bo"}).find("two different"), std::string::npos);
    EXPECT_NE(problem({"nothing", "", "ann", "bo"}).find("not in the project"), std::string::npos);
    EXPECT_NE(problem({"silent", "rear", "ann", "bo"}).find("no row \"rear\""), std::string::npos);
    EXPECT_NE(problem({"silent", "", "zed", "bo"}).find("attacker"), std::string::npos);
    EXPECT_NE(problem({"silent", "", "ann", "zed"}).find("victim"), std::string::npos);
    rig.world->poses["bo"] = PlanarPose{{0.0F, 0.0F, 50.0F}, 0.0F};
    EXPECT_NE(problem({"silent", "", "ann", "bo"}).find("fits"), std::string::npos) << "no row for a victim 50 m away";
    EXPECT_EQ(rig.sessions->Active(), 0U);
}

TEST(TakedownSessionsTest, ACharacterIsInOneTakedownAtATime) {
    Rig rig;
    ASSERT_NE(rig.sessions->Start({"silent", "far", "ann", "bo"}).id, 0U);
    EXPECT_NE(rig.sessions->Start({"silent", "far", "ann", "cy"}).problem.find("already"), std::string::npos);
    EXPECT_NE(rig.sessions->Start({"silent", "far", "cy", "bo"}).problem.find("already"), std::string::npos);
}

TEST(TakedownSessionsTest, ATakedownRunsToItsEndAndIsKeptForTheGameToAsk) {
    Rig rig;
    const SessionStart start = rig.sessions->Start({"silent", "far", "ann", "bo"});
    ASSERT_NE(start.id, 0U);
    rig.Run(1.0);
    const std::optional<SessionInfo> mid = rig.sessions->Info(start.id);
    ASSERT_TRUE(mid.has_value());
    EXPECT_FALSE(mid->finished);
    rig.Run(15.0);
    const std::optional<SessionInfo> done = rig.sessions->Info(start.id);
    ASSERT_TRUE(done.has_value());
    EXPECT_TRUE(done->finished);
    EXPECT_EQ(done->state, FlowState::Finished);
    EXPECT_EQ(rig.sessions->Active(), 0U);
    // The characters are free for another.
    EXPECT_NE(rig.sessions->Start({"silent", "far", "ann", "bo"}).id, start.id);
    EXPECT_FALSE(rig.sessions->Info(9999U).has_value());
}

TEST(TakedownSessionsTest, TheGameCanInterruptARunningOneOnly) {
    Rig rig;
    const SessionStart start = rig.sessions->Start({"silent", "far", "ann", "bo"});
    rig.Run(0.3);
    ASSERT_TRUE(rig.sessions->Interrupt(start.id, "alarm"));
    rig.Run(0.2);
    const std::optional<SessionInfo> info = rig.sessions->Info(start.id);
    ASSERT_TRUE(info.has_value());
    EXPECT_TRUE(info->finished);
    EXPECT_EQ(info->state, FlowState::Interrupted);
    EXPECT_EQ(info->reason, "alarm");
    EXPECT_FALSE(rig.sessions->Interrupt(start.id, "again")) << "it is over";
    EXPECT_FALSE(rig.sessions->Interrupt(777U, "nobody"));
}

TEST(TakedownSessionsTest, WhatTheWorldCouldNotDoIsToldOnceInTheNotices) {
    Rig rig;
    rig.world->unplayable = "fall";
    const SessionStart start = rig.sessions->Start({"silent", "far", "ann", "bo"});
    ASSERT_NE(start.id, 0U);
    rig.Run(15.0);
    const std::vector<std::string> notices = rig.sessions->TakeNotices();
    const auto count = std::ranges::count_if(notices, [](const std::string& n) { return n.find("fall") != std::string::npos; });
    EXPECT_EQ(count, 1);
    EXPECT_TRUE(rig.sessions->TakeNotices().empty()) << "taken once";
}

TEST(TakedownSessionsTest, TheNumberOfRunningTakedownsIsBounded) {
    Rig rig;
    SessionDependencies deps;
    deps.findSet = [](const std::string&) { return MakeSet(); };
    deps.clipDuration = [](const std::string&, double& seconds) {
        seconds = 1.0;
        return true;
    };
    deps.world = rig.world;
    TakedownSessions sessions(deps);
    for (std::size_t i = 0U; i < TakedownSessions::kMaximumActive; ++i) {
        rig.world->poses["a" + std::to_string(i)] = PlanarPose{};
        rig.world->poses["v" + std::to_string(i)] = PlanarPose{{0.0F, 0.0F, 6.0F}, 0.0F};
        ASSERT_NE(sessions.Start({"silent", "far", "a" + std::to_string(i), "v" + std::to_string(i)}).id, 0U);
    }
    rig.world->poses["x"] = PlanarPose{};
    rig.world->poses["y"] = PlanarPose{{0.0F, 0.0F, 6.0F}, 0.0F};
    EXPECT_NE(sessions.Start({"silent", "far", "x", "y"}).problem.find("too many"), std::string::npos);
}

TEST(TakedownSessionsTest, WithoutADependencyItSaysItIsNotSetUp) {
    TakedownSessions sessions(SessionDependencies{});
    EXPECT_NE(sessions.Start({"silent", "", "a", "b"}).problem.find("not set up"), std::string::npos);
    sessions.Update(-1.0);
    EXPECT_EQ(sessions.Active(), 0U);
}

} // namespace
} // namespace AE::PoseDrive
