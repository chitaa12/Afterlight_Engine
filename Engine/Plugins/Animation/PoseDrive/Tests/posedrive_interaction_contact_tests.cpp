// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "posedrive_takedown_contact.h"

#include <cmath>
#include <limits>
#include <numbers>

#include <gtest/gtest.h>

namespace AE::PoseDrive {
namespace {

constexpr float kPi = std::numbers::pi_v<float>;

float Distance(const Math::Vector3& a, const Math::Vector3& b) {
    return std::hypot(std::hypot(a.x - b.x, a.y - b.y), a.z - b.z);
}

/// Built so the attacker stands at the origin facing +Z and the victim 1 m ahead facing back, when the anchor is between
/// them. The hands are 0.1 m apart in the clips.
TakedownRow MakeRow(const AnchorSide side = AnchorSide::Between) {
    TakedownRow row;
    row.id = "rear";
    row.attacker = "actor";
    row.victim = "target";
    row.pair.id = "rear";
    row.pair.leader = "actor";
    row.pair.roles = {InteractionRole{"actor", "strike", PlanarPose{{0.0F, 0.0F, 0.5F}, 0.0F}, {InteractionContact{"hand", {0.0F, 1.2F, 0.7F}}}},
                      InteractionRole{"target", "fall", PlanarPose{{0.0F, 0.0F, 0.5F}, kPi}, {InteractionContact{"neck", {0.0F, 1.2F, 0.7F}}}}};
    row.anchor = side;
    row.toleranceGround = 0.2F;
    row.toleranceTurn = 0.3F;
    return row;
}

const PlanarPose kAttacker{{0.0F, 0.0F, 0.0F}, 0.0F};
const PlanarPose kVictim{{0.0F, 0.0F, 1.0F}, kPi};

TEST(TakedownContactTest, CharactersStandingAsTheClipsWereMadeAreReadyAtOnce) {
    const TakedownAlignment alignment = AlignTakedown(MakeRow(), kAttacker, kVictim);
    ASSERT_TRUE(alignment.valid) << alignment.problem;
    EXPECT_NEAR(alignment.anchor.position.z, 0.5F, 1e-5F);
    EXPECT_NEAR(Distance(alignment.attackerPlace.position, kAttacker.position), 0.0F, 1e-4F);
    EXPECT_NEAR(Distance(alignment.victimPlace.position, kVictim.position), 0.0F, 1e-4F);
    EXPECT_NEAR(alignment.attackerGap.ground, 0.0F, 1e-4F);
    EXPECT_TRUE(alignment.attackerReady);
    EXPECT_TRUE(alignment.victimReady);
    EXPECT_TRUE(alignment.ready);
    EXPECT_NEAR(alignment.contactResidual, 0.0F, 1e-4F) << "no link: nothing to meet";
}

TEST(TakedownContactTest, ACharacterTooFarOrTurnedTooMuchIsNotReady) {
    // Between: move the victim a metre to the side; the anchor moves with it, so neither is where its clip wants.
    const TakedownAlignment far = AlignTakedown(MakeRow(), kAttacker, PlanarPose{{1.0F, 0.0F, 1.0F}, kPi});
    EXPECT_FALSE(far.ready);
    EXPECT_GT(far.victimGap.ground, 0.2F);
    // Turned too much, in place.
    const TakedownAlignment turned = AlignTakedown(MakeRow(), kAttacker, PlanarPose{kVictim.position, kPi - 1.0F});
    EXPECT_FALSE(turned.victimReady);
    EXPECT_GT(turned.victimGap.turn, 0.3F);
}

TEST(TakedownContactTest, TheAnchorIsOnTheSideTheRowSays) {
    EXPECT_EQ(AlignTakedown(MakeRow(AnchorSide::Attacker), kAttacker, kVictim).anchor, kAttacker);
    EXPECT_EQ(AlignTakedown(MakeRow(AnchorSide::Victim), kAttacker, kVictim).anchor, kVictim);
    for (const AnchorSide side : {AnchorSide::Between, AnchorSide::Attacker, AnchorSide::Victim}) {
        const TakedownRow row = MakeRow(side);
        const TakedownAlignment alignment = AlignTakedown(row, kAttacker, kVictim);
        ASSERT_TRUE(alignment.valid);
        // Each clip's own anchor lands on the world anchor from its place.
        const PlanarPose landed = Compose(alignment.attackerPlace, row.pair.roles[0].anchor);
        EXPECT_NEAR(Distance(landed.position, alignment.anchor.position), 0.0F, 1e-4F);
        EXPECT_NEAR(WrapAngle(landed.yaw - alignment.anchor.yaw), 0.0F, 1e-4F);
    }
}

TEST(TakedownContactTest, TheVictimIsBroughtToMeetTheAttackersContact) {
    TakedownRow row = MakeRow();
    row.pair.roles[1].contacts = {InteractionContact{"neck", {0.0F, 1.2F, 0.8F}}};
    row.pair.links = {ContactLink{"actor", "hand", "target", "neck", 1.0F}};
    const TakedownAlignment alignment = AlignTakedown(row, kAttacker, kVictim);
    ASSERT_TRUE(alignment.valid) << alignment.problem;
    EXPECT_GT(Distance(alignment.victimPlace.position, kVictim.position), 0.05F) << "moved to meet the hand";
    EXPECT_NEAR(Distance(alignment.attackerPlace.position, kAttacker.position), 0.0F, 1e-4F) << "the attacker keeps its place";
    EXPECT_LT(alignment.contactResidual, 1e-3F) << "one link: they meet";
}

TEST(TakedownContactTest, ABadRowOrPoseGivesNoAlignmentAndSaysWhy) {
    TakedownRow row = MakeRow();
    row.pair.roles[0].clip.clear();
    const TakedownAlignment bad = AlignTakedown(row, kAttacker, kVictim);
    EXPECT_FALSE(bad.valid);
    EXPECT_FALSE(bad.problem.empty());
    EXPECT_FALSE(bad.ready);
    const TakedownAlignment nan = AlignTakedown(MakeRow(), kAttacker, PlanarPose{{std::numeric_limits<float>::quiet_NaN(), 0.0F, 0.0F}, 0.0F});
    EXPECT_FALSE(nan.valid);
    EXPECT_NE(nan.problem.find("finite"), std::string::npos);
}

TEST(TakedownContactTest, StepTowardMovesALimitedWayAndArrivesWithoutOvershooting) {
    const PlanarPose from{{0.0F, 0.0F, 0.0F}, 0.0F};
    const PlanarPose to{{3.0F, 1.0F, 4.0F}, 2.0F};
    const PlanarPose first = StepToward(from, to, 1.0F, 0.5F);
    EXPECT_NEAR(std::hypot(first.position.x, first.position.z), 1.0F, 1e-5F);
    EXPECT_NEAR(first.position.y, 1.0F / 5.0F, 1e-5F) << "the height follows the same fraction";
    EXPECT_NEAR(first.yaw, 0.5F, 1e-6F);
    PlanarPose at = from;
    for (int i = 0; i < 20; ++i) {
        at = StepToward(at, to, 1.0F, 0.5F);
    }
    EXPECT_EQ(at.position, to.position);
    EXPECT_NEAR(at.yaw, to.yaw, 1e-5F);
    EXPECT_EQ(StepToward(from, to, 100.0F, 100.0F).position, to.position) << "closer than a step: it arrives";
    // The short way round: from just under pi to just over -pi is a small turn.
    const PlanarPose across = StepToward(PlanarPose{{}, 3.0F}, PlanarPose{{}, -3.0F}, 1.0F, 0.2F);
    EXPECT_NEAR(across.yaw, WrapAngle(3.0F + 0.2F), 1e-5F);
    EXPECT_EQ(StepToward(from, to, 0.0F, 0.0F), from) << "no allowance: it stays";
    EXPECT_EQ(StepToward(from, to, std::numeric_limits<float>::quiet_NaN(), 1.0F).position, from.position);
}

} // namespace
} // namespace AE::PoseDrive
