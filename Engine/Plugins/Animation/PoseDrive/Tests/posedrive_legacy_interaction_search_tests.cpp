// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "posedrive_takedown_search.h"

#include <limits>
#include <numbers>
#include <string>
#include <vector>

#include <gtest/gtest.h>

namespace AE::PoseDrive {
namespace {

constexpr float kPi = std::numbers::pi_v<float>;

TraversalCondition Range(const std::string& name, const double min, const double max) {
    TraversalCondition condition;
    condition.name = name;
    condition.hasMin = condition.hasMax = true;
    condition.min = min;
    condition.max = max;
    return condition;
}

TakedownRow MakeRow(const std::string& id, std::vector<TraversalCondition> start) {
    TakedownRow row;
    row.id = id;
    row.attacker = "actor";
    row.victim = "target";
    row.pair.id = id;
    row.pair.leader = "actor";
    row.pair.roles = {InteractionRole{"actor", id + "-a", PlanarPose{}, {}}, InteractionRole{"target", id + "-v", PlanarPose{}, {}}};
    row.pair.start = std::move(start);
    return row;
}

/// Rear: the victim ahead facing away; front: ahead facing us; side: off to one side. All by ranges.
std::shared_ptr<const TakedownSet> MakeSet(const std::string& id = "silent") {
    auto set = std::make_shared<TakedownSet>();
    set->id = id;
    set->rows = {MakeRow("rear", {Range("partner.distance", 0.0, 2.0), Range("partner.angle", 0.0, 0.7), Range("partner.turn", 0.0, 0.8)}),
                 MakeRow("front", {Range("partner.distance", 0.0, 2.0), Range("partner.angle", 0.0, 0.7), Range("partner.turn", 2.3, 3.15)}),
                 MakeRow("side", {Range("partner.distance", 0.0, 2.0), Range("partner.angle", 0.9, 2.2)})};
    return set;
}

PlanarPose At(const float x, const float z, const float yaw) {
    return PlanarPose{{x, 0.0F, z}, yaw};
}

std::string FirstRow(const TakedownSearch& search) {
    return search.candidates.empty() ? std::string() : search.candidates.front().Row().id;
}

TEST(TakedownSearchTest, TheRowIsChosenByWhereTheVictimIsAndWhichWayItFaces) {
    const std::vector<std::shared_ptr<const TakedownSet>> sets{MakeSet()};
    const PlanarPose attacker = At(0, 0, 0.0F);
    EXPECT_EQ(FirstRow(SearchTakedown(sets, attacker, At(0, 1.0F, 0.0F), {})), "rear") << "ahead, facing away";
    EXPECT_EQ(FirstRow(SearchTakedown(sets, attacker, At(0, 1.0F, kPi), {})), "front") << "ahead, facing us";
    EXPECT_EQ(FirstRow(SearchTakedown(sets, attacker, At(0, 1.0F, -kPi + 0.1F), {})), "front") << "the size of the turn, so either side";
    EXPECT_EQ(FirstRow(SearchTakedown(sets, attacker, At(1.2F, 0.2F, 1.0F), {})), "side") << "off to the right";
    EXPECT_EQ(FirstRow(SearchTakedown(sets, attacker, At(-1.2F, 0.2F, -1.0F), {})), "side") << "the same on the left";
    EXPECT_TRUE(SearchTakedown(sets, attacker, At(0, 5.0F, 0.0F), {}).candidates.empty()) << "out of reach";
    EXPECT_TRUE(SearchTakedown(sets, attacker, At(0, 1.0F, kPi / 2.0F), {}).candidates.empty()) << "ahead but turned across: no row for it";
}

TEST(TakedownSearchTest, AFoundRowLeadsBackToItsSetAndRow) {
    const auto first = MakeSet("alpha");
    const auto second = MakeSet("beta");
    const std::vector<std::shared_ptr<const TakedownSet>> sets{first, second};
    const TakedownSearch search = SearchTakedown(sets, At(0, 0, 0.0F), At(0, 1.0F, 0.0F), {});
    ASSERT_EQ(search.candidates.size(), 2U);
    EXPECT_EQ(search.candidates[0].set->id, "alpha") << "the same fit: the earlier set";
    EXPECT_EQ(search.candidates[1].set->id, "beta");
    EXPECT_EQ(search.candidates[0].Row().id, "rear");
    EXPECT_EQ(search.candidates[0].row, 0U);
    EXPECT_EQ(search.candidates[0].Row().attacker, "actor");
}

TEST(TakedownSearchTest, TheMoreComfortableRowComesFirst) {
    auto set = std::make_shared<TakedownSet>();
    set->id = "mixed";
    set->rows = {MakeRow("tight", {Range("partner.distance", 0.9, 1.1)}), MakeRow("wide", {Range("partner.distance", 0.0, 4.0)}),
                 MakeRow("always", {})};
    const std::vector<std::shared_ptr<const TakedownSet>> sets{set};
    const TakedownSearch search = SearchTakedown(sets, At(0, 0, 0.0F), At(0, 1.0F, 0.0F), {});
    ASSERT_EQ(search.candidates.size(), 3U);
    EXPECT_EQ(search.candidates[0].Row().id, "always");
    EXPECT_TRUE(std::isinf(search.candidates[0].margin));
    EXPECT_EQ(search.candidates[1].Row().id, "wide");
    EXPECT_EQ(search.candidates[2].Row().id, "tight");
}

TEST(TakedownSearchTest, TheAttackerAlwaysLeadsAndGraphNumbersAreAsked) {
    auto set = std::make_shared<TakedownSet>();
    set->id = "quiet";
    set->rows = {MakeRow("hush", {Range("noise", 0.0, 0.3), Range("partner.angle", 0.0, 0.7)})};
    const std::vector<std::shared_ptr<const TakedownSet>> sets{set};
    const PlanarPose attacker = At(0, 0, 0.0F);
    const PlanarPose behind = At(0, -1.0F, 0.0F);
    const auto silent = [](const std::string& name, double& value) {
        value = 0.1;
        return name == "noise";
    };
    EXPECT_TRUE(SearchTakedown(sets, attacker, At(0, 1.0F, 0.0F), {}).candidates.empty()) << "no number given";
    EXPECT_EQ(SearchTakedown(sets, attacker, At(0, 1.0F, 0.0F), {}).missingNumbers, std::vector<std::string>{"noise"});
    EXPECT_EQ(SearchTakedown(sets, attacker, At(0, 1.0F, 0.0F), silent).candidates.size(), 1U);
    // The victim is behind the attacker, but the same two seen the other way round would fit: the victim never leads.
    EXPECT_TRUE(SearchTakedown(sets, attacker, behind, silent).candidates.empty());
    EXPECT_EQ(SearchTakedown(sets, behind, attacker, silent).candidates.size(), 1U);
}

TEST(TakedownSearchTest, BadPosesAndNoSetsFitNothing) {
    const std::vector<std::shared_ptr<const TakedownSet>> sets{MakeSet(), nullptr};
    const TakedownSearch bad = SearchTakedown(sets, At(0, 0, 0.0F), At(std::numeric_limits<float>::quiet_NaN(), 1.0F, 0.0F), {});
    EXPECT_TRUE(bad.candidates.empty());
    EXPECT_FALSE(bad.problem.empty());
    EXPECT_TRUE(SearchTakedown({}, At(0, 0, 0.0F), At(0, 1.0F, 0.0F), {}).candidates.empty());
}

} // namespace
} // namespace AE::PoseDrive
