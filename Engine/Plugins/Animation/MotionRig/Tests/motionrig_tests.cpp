// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#include "motionrig.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <gtest/gtest.h>
#include <limits>
#include <numbers>
#include <thread>

namespace AE::MotionRig {
namespace {
using Matrix = std::array<std::array<double, 4>, 4>;
Matrix MatrixOf(const AeBoneTransform &t) {
    const double x = t.rotation[0], y = t.rotation[1], z = t.rotation[2], w = t.rotation[3];
    Matrix m{{{1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w), t.position[0]},
              {2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w), t.position[1]},
              {2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y), t.position[2]},
              {0, 0, 0, 1}}};
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
            m[i][j] *= t.scale[j];
    return m;
}
Matrix Product(const Matrix &a, const Matrix &b) {
    Matrix out{};
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j)
            for (int k = 0; k < 4; ++k)
                out[i][j] += a[i][k] * b[k][j];
    return out;
}
struct Rig {
    std::array<AeGraphPoseBone, 5> bones{{{"upperarm_l", -1}, {"lowerarm_l", 0}, {"hand_l", 1},
                                         {"head", -1}, {"chest", -1}}};
    std::array<AeBoneTransform, 5> local{{{{0, 0, 0}, {0, 0, 0, 1}, {1, 1, 1}},
                                          {{1, 0, 0}, {0, 0, 0, 1}, {1, 1, 1}},
                                          {{1, 0, 0}, {0, 0, 0, 1}, {1, 1, 1}},
                                          {{0, 0, 0}, {0, 0, 0, 1}, {1, 1, 1}},
                                          {{0, 0, 0}, {0, 0, 0, 1}, {1, 1, 1}}}};
    ArmSettings settings;
    Rig() {
        settings.target[0] = 1;
        settings.target[1] = 1;
        settings.target[2] = 0;
        settings.pole[0] = 0;
        settings.pole[1] = 1;
    }
    SolveStatus Solve(ElbowClearanceState *state = nullptr, float dt = 0) {
        AeGraphPose p{sizeof(p), static_cast<uint32_t>(bones.size()), bones.data(), local.data()};
        return ApplyArm(p, settings, state, dt);
    }
    Matrix Elbow() const { return Product(MatrixOf(local[0]), MatrixOf(local[1])); }
    Matrix Hand() const { return Product(Product(MatrixOf(local[0]), MatrixOf(local[1])), MatrixOf(local[2])); }
    void ExpectTarget(double x, double y, double z) const {
        const auto hand = Hand();
        EXPECT_NEAR(hand[0][3], x, 1e-4);
        EXPECT_NEAR(hand[1][3], y, 1e-4);
        EXPECT_NEAR(hand[2][3], z, 1e-4);
    }
};
double ForearmDistance(const Rig &rig, const std::array<double, 3> &center) {
    const Matrix elbow = rig.Elbow(), hand = rig.Hand();
    double dot = 0, length2 = 0;
    for (int i = 0; i < 3; ++i) {
        dot += (center[i] - elbow[i][3]) * (hand[i][3] - elbow[i][3]);
        length2 += std::pow(hand[i][3] - elbow[i][3], 2);
    }
    const double t = std::clamp(dot / length2, 0.0, 1.0);
    double distance2 = 0;
    for (int i = 0; i < 3; ++i)
        distance2 += std::pow(center[i] - elbow[i][3] - t * (hand[i][3] - elbow[i][3]), 2);
    return std::sqrt(distance2);
}

TEST(MotionRig, ElbowGuideMovesWithTheTorsoWithoutChangingTheWrist) {
    for (float sign : {-1.0F, 1.0F}) {
        Rig r;
        r.settings.anchored = false;
        r.settings.target[0] = 1.2F;
        r.settings.target[1] = 0;
        r.settings.poleFrame = "chest";
        if (sign < 0.0F) {
            r.local[4].rotation[0] = 1.0F;
            r.local[4].rotation[3] = 0.0F;
        }
        ASSERT_EQ(r.Solve(), SolveStatus::Applied);
        r.ExpectTarget(1.2, 0, 0);
        EXPECT_NEAR(r.Elbow()[1][3], sign * 0.8, 1e-4);
    }
}

TEST(MotionRig, ForearmAvoidsBothMovingBodyProxiesWithoutShiftingTheHand) {
    for (const float offset : {-0.1F, 0.0F, 0.1F}) {
        Rig r;
        r.settings.anchored = false;
        r.settings.avoidBody = true;
        r.settings.face.radius = 0.26F;
        r.settings.chest.radius = 0.23F;
        r.local[3].position[0] = 0.18F + offset;
        r.local[3].position[1] = 0.99F;
        r.local[4].position[0] = 0.65F;
        r.local[4].position[1] = 0.98F;
        r.local[4].position[2] = -0.17F;
        ASSERT_EQ(r.Solve(), SolveStatus::Applied);
        r.ExpectTarget(1, 1, 0);
        EXPECT_GE(ForearmDistance(r, {0.18 + offset, 0.99, 0}), 0.295 - 1e-4);
        EXPECT_GE(ForearmDistance(r, {0.65, 0.98, -0.17}), 0.265 - 1e-4);
    }
}

TEST(MotionRig, ElbowReturnsTowardGuideGraduallyAfterClearance) {
    Rig blocked;
    blocked.settings.anchored = false;
    blocked.settings.avoidBody = true;
    blocked.settings.face.radius = 0.31F;
    blocked.settings.chest.radius = 0.0F;
    blocked.local[3].position[0] = 0.0F;
    blocked.local[3].position[1] = 1.0F;
    ElbowClearanceState state;
    ASSERT_EQ(blocked.Solve(&state, 1.0F / 60.0F), SolveStatus::Applied);
    ASSERT_GT(std::abs(state.bendAngle), 0.1F);
    const float started = state.bendAngle;
    Rig clear;
    clear.settings = blocked.settings;
    clear.local[3].position[1] = 5.0F;
    ASSERT_EQ(clear.Solve(&state, 0.0F), SolveStatus::Applied);
    EXPECT_NEAR(state.bendAngle, started, 1e-5);
    for (int frame = 0; frame < 50; ++frame) {
        Rig next;
        next.settings = clear.settings;
        next.local[3].position[1] = 5.0F;
        const float before = state.bendAngle;
        ASSERT_EQ(next.Solve(&state, 1.0F / 60.0F), SolveStatus::Applied);
        EXPECT_LE(std::abs(state.bendAngle - before), 0.053F);
        next.ExpectTarget(1, 1, 0);
    }
    EXPECT_NEAR(state.bendAngle, 0.0F, 1e-5);
}

TEST(MotionRig, BlockedForearmReportsLimitButPreservesTheHandTarget) {
    Rig r;
    r.settings.anchored = false;
    r.settings.avoidBody = true;
    r.settings.face.radius = 0.25F;
    r.settings.chest.radius = 0.0F;
    r.local[3].position[0] = 1.0F;
    r.local[3].position[1] = 1.0F;
    EXPECT_EQ(r.Solve(), SolveStatus::ClearanceLimited);
    r.ExpectTarget(1, 1, 0);
}

TEST(MotionRig, HeadAimFollowsHeadTurns) {
    for (const float yaw : {-0.5F, 0.0F, 0.5F}) {
        Rig r;
        r.local[3].position[1] = 0.5F;
        r.local[3].rotation[1] = std::sin(yaw / 2);
        r.local[3].rotation[3] = std::cos(yaw / 2);
        r.settings.headAim = true;
        r.settings.aimDistance = 1.0F;
        ASSERT_EQ(r.Solve(), SolveStatus::Applied);
        r.ExpectTarget(std::sin(yaw), 0.5, std::cos(yaw));
    }
}
TEST(MotionRig, HeadAimClampsAlongRayInsteadOfFromShoulder) {
    Rig r;
    r.local[3].position[1] = 1.0F;
    r.settings.headAim = true;
    r.settings.aimDistance = 4.0F;
    r.settings.minimumBendDegrees = 0.0F;
    ASSERT_EQ(r.Solve(), SolveStatus::Clamped);
    r.ExpectTarget(0.0, 1.0, std::sqrt(3.0));
    EXPECT_FLOAT_EQ(r.local[1].position[0], 1.0F);
    EXPECT_FLOAT_EQ(r.local[2].position[0], 1.0F);
}
TEST(MotionRig, HeadAimRespectsMinimumReachOnBothSidesOfShoulder) {
    for (const float preferred : {0.8F, 1.2F}) {
        Rig r;
        r.local[3].position[2] = -1.0F;
        r.settings.headAim = true;
        r.settings.aimDistance = preferred;
        r.settings.maximumBendDegrees = 120.0F;
        ASSERT_EQ(r.Solve(), SolveStatus::Clamped);
        r.ExpectTarget(0, 0, preferred < 1.0F ? -1.0 : 1.0);
    }
}
TEST(MotionRig, HeadAimMissAndBackwardIntersectionPreserveInputPose) {
    for (const bool behind : {false, true}) {
        Rig r;
        r.local[3].position[behind ? 2 : 1] = 3.0F;
        r.settings.headAim = true;
        const auto before = r.local;
        ASSERT_EQ(r.Solve(), SolveStatus::AimUnreachable);
        EXPECT_EQ(0, std::memcmp(before.data(), r.local.data(), sizeof(before)));
    }
}
TEST(MotionRig, HeadAimRejectsZeroForward) {
    Rig r;
    r.settings.headAim = true;
    r.settings.aimAxis[2] = 0.0F;
    EXPECT_EQ(r.Solve(), SolveStatus::InvalidSettings);
}
TEST(MotionRig, ReachesTargetWithoutChangingBoneLengths) {
    Rig r;
    const auto before = r.local;
    ASSERT_EQ(r.Solve(), SolveStatus::Applied);
    r.ExpectTarget(1, 1, 0);
    for (int i = 0; i < 4; ++i) {
        EXPECT_EQ(std::memcmp(before[i].position, r.local[i].position, sizeof(before[i].position)), 0);
        EXPECT_EQ(std::memcmp(before[i].scale, r.local[i].scale, sizeof(before[i].scale)), 0);
    }
    const auto hand = r.Hand();
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
            EXPECT_NEAR(hand[i][j], i == j ? 1 : 0, 1e-4);
}
TEST(MotionRig, AnchorPitchSweepMaintainsOffsetAndOrientation) {
    for (int angle = -60; angle <= 80; angle += 2) {
        Rig r;
        const double half = angle * 3.141592653589793 / 360;
        r.local[3].rotation[0] = static_cast<float>(std::sin(half));
        r.local[3].rotation[3] = static_cast<float>(std::cos(half));
        ASSERT_EQ(r.Solve(), SolveStatus::Applied);
        r.ExpectTarget(1, std::cos(2 * half), std::sin(2 * half));
        const auto hand = r.Hand(), anchor = MatrixOf(r.local[3]);
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j)
                EXPECT_NEAR(hand[i][j], anchor[i][j], 1e-4);
    }
}

TEST(MotionRig, AnchorRelativeElbowTracksAnchorRoll) {
    for (int angle = -150; angle <= 150; angle += 15) {
        Rig r;
        const double radians = angle * 3.141592653589793 / 180.0;
        r.local[3].rotation[2] = static_cast<float>(std::sin(radians / 2));
        r.local[3].rotation[3] = static_cast<float>(std::cos(radians / 2));
        r.settings.target[0] = 1.2F;
        r.settings.target[1] = r.settings.target[2] = 0;
        r.settings.pole[0] = 0;
        r.settings.pole[1] = 1;
        r.settings.pole[2] = 0;
        r.settings.poleAnchored = true;
        ASSERT_EQ(r.Solve(), SolveStatus::Applied);
        const auto elbow = Product(MatrixOf(r.local[0]), MatrixOf(r.local[1]));
        EXPECT_NEAR(elbow[0][3], 0.6 * std::cos(radians) - 0.8 * std::sin(radians), 1e-4);
        EXPECT_NEAR(elbow[1][3], 0.6 * std::sin(radians) + 0.8 * std::cos(radians), 1e-4);
        r.ExpectTarget(1.2 * std::cos(radians), 1.2 * std::sin(radians), 0);
    }
}
TEST(MotionRig, RotatedParentsAndAnimatedJointsReachTarget) {
    for (int angle = -170; angle <= 170; angle += 17) {
        Rig r;
        const double half = angle * 3.141592653589793 / 360;
        r.local[0].rotation[2] = static_cast<float>(std::sin(half));
        r.local[0].rotation[3] = static_cast<float>(std::cos(half));
        r.local[1].rotation[2] = static_cast<float>(std::sin(half * 0.4));
        r.local[1].rotation[3] = static_cast<float>(std::cos(half * 0.4));
        r.settings.pole[0] = -0.7F;
        r.settings.pole[1] = 0.4F;
        const auto status = r.Solve();
        ASSERT_EQ(status, SolveStatus::Applied);
        r.ExpectTarget(1, 1, 0);
        const auto hand = r.Hand();
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j)
                EXPECT_NEAR(hand[i][j], i == j ? 1 : 0, 1e-4);
    }
}
TEST(MotionRig, UnreachableTargetClampsWithoutStretching) {
    Rig r;
    r.settings.target[0] = 100;
    r.settings.target[1] = 0;
    ASSERT_EQ(r.Solve(), SolveStatus::Clamped);
    const auto h = r.Hand();
    const double reach = std::sqrt(h[0][3] * h[0][3] + h[1][3] * h[1][3] + h[2][3] * h[2][3]);
    EXPECT_LE(reach, 2);
    EXPECT_GT(reach, 1.99);
}
TEST(MotionRig, ElbowLimitsControlReach) {
    Rig r;
    r.settings.minimumBendDegrees = 90;
    r.settings.maximumBendDegrees = 90;
    r.settings.target[0] = 5;
    r.settings.target[1] = 0;
    ASSERT_EQ(r.Solve(), SolveStatus::Clamped);
    r.ExpectTarget(std::sqrt(2.0), 0, 0);
}
TEST(MotionRig, TargetAtShoulderAndParallelPoleStayFinite) {
    Rig r;
    std::fill_n(r.settings.target, 3, 0);
    std::fill_n(r.settings.pole, 3, 0);
    EXPECT_EQ(r.Solve(), SolveStatus::Clamped);
    for (const auto &t : r.local)
        for (float q : t.rotation)
            EXPECT_TRUE(std::isfinite(q));
}
TEST(MotionRig, ZeroWeightIsExactPassthrough) {
    Rig r;
    r.settings.weight = 0;
    const auto before = r.local;
    EXPECT_EQ(r.Solve(), SolveStatus::Disabled);
    EXPECT_EQ(std::memcmp(before.data(), r.local.data(), sizeof(before)), 0);
}
TEST(MotionRig, PartialBlendMovesTowardTarget) {
    Rig r;
    r.settings.weight = 0.5F;
    ASSERT_EQ(r.Solve(), SolveStatus::Applied);
    const auto h = r.Hand();
    EXPECT_GT(h[1][3], 0);
    EXPECT_LT(h[1][3], 1);
    EXPECT_GT(h[0][3], 1);
}
TEST(MotionRig, InvalidInputsNeverPartiallyModifyPose) {
    for (int failure = 0; failure < 8; ++failure) {
        Rig r;
        switch (failure) {
        case 0:
            r.settings.target[0] = std::numeric_limits<float>::quiet_NaN();
            break;
        case 1:
            r.settings.lower = "missing";
            break;
        case 2:
            r.local[1].position[0] = 0;
            break;
        case 3:
            r.bones[1].parent = 2;
            break;
        case 4:
            r.local[0].scale[1] = 2;
            break;
        case 5:
            r.settings.minimumBendDegrees = 170;
            r.settings.maximumBendDegrees = 10;
            break;
        case 6:
            r.settings.anchor = "hand_l";
            break;
        case 7:
            std::fill_n(r.settings.orientation, 4, 0);
            break;
        }
        const auto before = r.local;
        const auto status = r.Solve();
        EXPECT_NE(status, SolveStatus::Applied);
        EXPECT_NE(status, SolveStatus::Clamped);
        EXPECT_EQ(std::memcmp(before.data(), r.local.data(), sizeof(before)), 0);
    }
}
TEST(MotionRig, UniformScaleSupported) {
    Rig r;
    std::fill_n(r.local[0].scale, 3, 2);
    std::fill_n(r.local[3].scale, 3, 2);
    ASSERT_EQ(r.Solve(), SolveStatus::Applied);
    r.ExpectTarget(2, 2, 0);
}
TEST(MotionRig, AcceptsNumericalScaleDriftInAnImportedIdlePose) {
    Rig r;
    // Exported glTF idle frames can give nominal unit scale three slightly
    // different floating-point values, including on unrelated leg bones.
    r.local[0].scale[0] = 1.00000083F;
    r.local[0].scale[1] = 0.99999952F;
    r.local[0].scale[2] = 1.00000036F;
    r.local[4].scale[0] = 1.00000012F;
    r.local[4].scale[1] = 0.99999976F;
    r.local[4].scale[2] = 1.00000155F;
    ASSERT_EQ(r.Solve(), SolveStatus::Applied);
    r.ExpectTarget(1, 1, 0);
}

TEST(MotionRig, StillRejectsNonuniformOrReflectedScale) {
    for (const float authoredScale : {1.001F, -1.0F, 0.0F}) {
        Rig r;
        r.local[1].scale[2] = authoredScale;
        const auto before = r.local;
        EXPECT_EQ(r.Solve(), SolveStatus::UnsupportedScale);
        EXPECT_EQ(std::memcmp(before.data(), r.local.data(), sizeof(before)), 0);
    }
}

struct StandingRig {
    std::array<AeGraphPoseBone, 10> bones{{
        {"root", -1}, {"hips", 0}, {"upperleg_l", 1}, {"lowerleg_l", 2}, {"foot_l", 3},
        {"upperleg_r", 1}, {"lowerleg_r", 5}, {"foot_r", 6}, {"LookAt_Target", 0}, {"head", 1}}};
    std::array<AeBoneTransform, 10> local{};
    StandingRig() {
        const float positions[10][3]{{0,0,0}, {0,0.9F,0}, {0.19F,0,0}, {0,-0.42F,0.15F},
                                    {0,-0.39F,-0.1F}, {-0.19F,0,0}, {0,-0.42F,0.15F},
                                    {0,-0.39F,-0.1F}, {3,0.9F,0}, {0,0.75F,0}};
        for (std::size_t i = 0; i < local.size(); ++i) {
            std::copy_n(positions[i], 3, local[i].position);
            local[i].rotation[3] = 1;
            std::fill_n(local[i].scale, 3, 1);
        }
    }
    SolveStatus Step(PlantedTurnState &state, float dt, const PlantedTurnSettings &settings = {}) {
        AeGraphPose p{sizeof(p), static_cast<uint32_t>(bones.size()), bones.data(), local.data()};
        return ApplyPlantedTurn(p, settings, state, dt);
    }
    Matrix World(int i) const {
        return bones[i].parent < 0 ? MatrixOf(local[i]) : Product(World(bones[i].parent), MatrixOf(local[i]));
    }
};

TEST(MotionRig, TurnsThePelvisWhileBothAnkleTransformsStayPlanted) {
    StandingRig input;
    PlantedTurnSettings settings;
    settings.startDegrees = 60.0F;
    PlantedTurnState state;
    for (int frame = 0; frame < 60; ++frame) {
        StandingRig animated = input;
        ASSERT_EQ(animated.Step(state, 1.0F/60.0F, settings), SolveStatus::Applied);
        for (int foot : {4, 7}) {
            const auto original = input.World(foot), planted = animated.World(foot);
            for (int i = 0; i < 3; ++i)
                for (int j = 0; j < 4; ++j)
                    EXPECT_NEAR(planted[i][j], original[i][j], 0.0001);
        }
        EXPECT_NEAR(animated.World(0)[0][0], 1, 1e-6);
        EXPECT_NEAR(animated.World(1)[1][3], 0.9F, 1e-6);
    }
    EXPECT_NEAR(state.yaw, 30.0F * std::numbers::pi_v<float>/180.0F, 0.0001);
}
TEST(MotionRig, PlantedTurnCanPreserveTheLookSolvedUpstream) {
    StandingRig original;
    original.local[9].rotation[1] = 0.6F;
    original.local[9].rotation[3] = 0.8F;
    PlantedTurnSettings settings;
    settings.stabilize = "head";
    PlantedTurnState state;
    StandingRig modified = original;
    ASSERT_EQ(modified.Step(state, 0.1F, settings), SolveStatus::Applied);
    EXPECT_GT(state.yaw, 0.05F);
    const auto before = original.World(9), after = modified.World(9);
    for (int row = 0; row < 3; ++row)
        for (int col = 0; col < 3; ++col)
            EXPECT_NEAR(before[row][col], after[row][col], 0.0001);
    settings.stabilize = "foot_l";
    EXPECT_EQ(modified.Step(state, 0.1F, settings), SolveStatus::InvalidSkeleton);
}

TEST(MotionRig, RootPelvisIsSupportedWhenTheControlTargetIsSeparate) {
    StandingRig r;
    r.bones[1].parent = -1;
    const auto left = r.World(4), right = r.World(7);
    PlantedTurnState state;
    ASSERT_EQ(r.Step(state, 0.1F), SolveStatus::Applied);
    EXPECT_GT(state.yaw, 0.05F);
    for (int i = 0; i < 3; ++i) {
        EXPECT_NEAR(r.World(4)[i][3], left[i][3], 0.0001);
        EXPECT_NEAR(r.World(7)[i][3], right[i][3], 0.0001);
    }
}

TEST(MotionRig, TurnWithStraightLegsGivesUpTwistBeforeMovingAnkles) {
    StandingRig input;
    for (int i : {3,4,6,7}) input.local[i].position[2] = 0;
    auto solved = input;
    PlantedTurnState state;
    EXPECT_EQ(solved.Step(state, 0.1F), SolveStatus::Clamped);
    EXPECT_FLOAT_EQ(state.yaw, 0.0F);
    EXPECT_EQ(std::memcmp(input.local.data(), solved.local.data(), sizeof(input.local)), 0);
}
TEST(MotionRig, PlantedTurnCannotUseATargetMovedByTheSamePelvis) {
    StandingRig r;
    r.bones[8].parent = 1;
    const auto before = r.local;
    PlantedTurnState state;
    EXPECT_EQ(r.Step(state, 0.1F), SolveStatus::InvalidSkeleton);
    EXPECT_EQ(std::memcmp(before.data(), r.local.data(), sizeof(before)), 0);
}
TEST(MotionRig, RearTurnProtectsTheSameFootPlantWhenReversedOrHeld) {
    StandingRig input;
    PlantedTurnState state;
    PlantedTurnSettings settings;
    settings.startDegrees = 60.0F;
    constexpr float rad = std::numbers::pi_v<float>/180.0F;
    float before = state.yaw;
    for (int angle = 90; angle <= 270; ++angle) {
        StandingRig r = input;
        r.local[8].position[0] = 3*std::sin(angle*rad);
        r.local[8].position[2] = 3*std::cos(angle*rad);
        ASSERT_EQ(r.Step(state, 1.0F/60.0F, settings), SolveStatus::Applied);
        EXPECT_LE(std::abs(before - state.yaw), 1.501F*rad);
        if (angle == 180)
            EXPECT_NEAR(state.yaw, 0.0F, 0.02F);
        before = state.yaw;
    }
    EXPECT_LT(state.yaw, -20.0F*rad);
    auto edited = input;
    ASSERT_EQ(edited.Step(state, 0.0F, settings), SolveStatus::Applied);
    EXPECT_FLOAT_EQ(before, state.yaw);
}

TEST(MotionRig, StepTurnLiftsOneAnkleAndKeepsTheSupportFrameSteady) {
    StandingRig input;
    PlantedTurnSettings settings;
    settings.step = true;
    settings.startDegrees = 60;
    PlantedTurnState state;
    bool seen[2]{};
    auto prior = input;
    std::array<Matrix, 2> support{};
    int lastSwing = -1;
    for (int frame = 0; frame < 105; ++frame) {
        StandingRig pose = input;
        const auto status = pose.Step(state, 1.0F / 60.0F, settings);
        ASSERT_TRUE(status == SolveStatus::Applied || status == SolveStatus::Clamped) << frame;
        if (state.swing >= 0) {
            const int swing = state.swing;
            const int supportFoot = swing == 0 ? 7 : 4;
            if (lastSwing != swing)
                support[swing] = prior.World(supportFoot);
            const auto byFrame = pose.World(supportFoot);
            for (int row = 0; row < 3; ++row)
                for (int col = 0; col < 4; ++col)
                    EXPECT_NEAR(byFrame[row][col], support[swing][row][col], 0.0001);
            const int raisedFoot = swing == 0 ? 4 : 7;
            if (pose.World(raisedFoot)[1][3] - input.World(raisedFoot)[1][3] > .03)
                seen[swing] = true;
        }
        lastSwing = state.swing;
        prior = pose;
    }
    EXPECT_TRUE(seen[0]);
    EXPECT_TRUE(seen[1]);
    EXPECT_EQ(state.swing, -1);
    EXPECT_GT(state.stanceYaw[0], 0.4F);
    EXPECT_GT(state.stanceYaw[1], 0.4F);
    for (const int foot : {4, 7}) {
        EXPECT_NEAR(prior.World(foot)[1][3], input.World(foot)[1][3], 0.0001);
        EXPECT_GT(std::abs(prior.World(foot)[2][3] - input.World(foot)[2][3]), 0.05F);
    }
}
TEST(MotionRig, StepTurnPausesAndFinishesAStartedSwingBeforeReversing) {
    StandingRig input;
    PlantedTurnSettings settings;
    settings.step = true;
    settings.startDegrees = 55;
    PlantedTurnState state;
    for (int i = 0; i < 8; ++i) {
        auto frame = input;
        ASSERT_EQ(frame.Step(state, 1.0F / 60.0F, settings), SolveStatus::Applied);
    }
    ASSERT_GE(state.swing, 0);
    ASSERT_GT(state.swingTime, 0.0F);
    const int swing = state.swing;
    const float landing = state.swingGoal;
    const float held = state.swingTime;
    auto edited = input;
    edited.local[8].position[0] *= -1;
    auto heldPose = edited;
    ASSERT_EQ(heldPose.Step(state, 0.0F, settings), SolveStatus::Applied);
    EXPECT_EQ(state.swing, swing);
    EXPECT_FLOAT_EQ(state.swingTime, held);
    for (int i = 0; i < 60; ++i) {
        auto frame = edited;
        const auto status = frame.Step(state, 1.0F / 60.0F, settings);
        ASSERT_TRUE(status == SolveStatus::Applied || status == SolveStatus::Clamped);
        if (state.swing < 0)
            break;
        EXPECT_EQ(state.swing, swing);
        EXPECT_FLOAT_EQ(state.swingGoal, landing);
    }
    EXPECT_FLOAT_EQ(state.stanceYaw[swing], landing);
    ASSERT_EQ(state.swing, -1);
    // An actual moving stance invalidates the cached anchor rather than sliding the authored foot back.
    auto moving = input;
    moving.local[4].position[2] += .05F;
    const auto authoredFoot = moving.World(4);
    EXPECT_EQ(moving.Step(state, 1.0F / 60.0F, settings), SolveStatus::Clamped);
    EXPECT_EQ(state.swing, -1);
    EXPECT_FLOAT_EQ(state.stanceYaw[0], 0.0F);
    EXPECT_NEAR(moving.World(4)[2][3], authoredFoot[2][3], 0.0001);
    settings.weight = 0;
    EXPECT_EQ(moving.Step(state, 1.0F / 60.0F, settings), SolveStatus::Disabled);
    EXPECT_FALSE(state.stanceReady);
}
TEST(MotionRig, StepTurnRejectsLiftBeyondLegReachWithoutUndoingPlants) {
    StandingRig r;
    PlantedTurnSettings settings;
    settings.step = true;
    settings.stepHeight = 0.15F;
    for (int i : {3,4,6,7}) {
        r.local[i].position[1] *= 0.06F;
        r.local[i].position[2] = 0.0F;
    }
    const auto before = r.local;
    PlantedTurnState state;
    EXPECT_EQ(r.Step(state, 0.1F, settings), SolveStatus::Clamped);
    EXPECT_EQ(state.swing, -1);
    EXPECT_EQ(std::memcmp(before.data(), r.local.data(), sizeof(before)), 0);
}

TEST(MotionRig, IndependentCharactersCanSolveConcurrently) {
    const auto solve = [] {
        for (int i = 0; i < 1000; ++i) {
            Rig r;
            ASSERT_EQ(r.Solve(), SolveStatus::Applied);
            r.ExpectTarget(1, 1, 0);
        }
    };
    std::thread first(solve), second(solve);
    first.join();
    second.join();
}
TEST(MotionRig, ArmTargetIgnoresAnchorInUnanchoredMode) {
    Rig r;
    r.settings.anchored = false;
    r.settings.anchor = "missing";
    ASSERT_EQ(r.Solve(), SolveStatus::Applied);
    r.ExpectTarget(1, 1, 0);
}
TEST(MotionRig, RejectsOversizedPoseBeforeAccess) {
    ArmSettings settings;
    AeGraphPose pose{sizeof(pose), 257, nullptr, nullptr};
    EXPECT_EQ(ApplyArm(pose, settings), SolveStatus::InvalidSkeleton);
}
TEST(MotionRig, AntiparallelTargetAndUnequalLengths) {
    Rig r;
    r.local[2].position[0] = 0.5F;
    r.settings.target[0] = -1;
    r.settings.target[1] = 0;
    ASSERT_EQ(r.Solve(), SolveStatus::Applied);
    r.ExpectTarget(-1, 0, 0);
}
struct EyeRig {
    std::array<AeGraphPoseBone, 6> bones{{{"head", -1}, {"socket", 0}, {"eye_l", 1},
                                        {"eye_r", 0}, {"LookAt_Target", -1}, {"eyelid", 0}}};
    std::array<AeBoneTransform, 6> input{};
    std::array<AeBoneTransform, 6> result{};
    EyeFocusSettings settings;
    EyeFocusState state;
    EyeRig() {
        for (auto &bone : input) {
            bone.rotation[3] = 1;
            std::fill_n(bone.scale, 3, 1);
        }
        input[2].position[0] = -0.032F;
        input[3].position[0] = 0.032F;
        input[4].position[2] = 2;
    }
    SolveStatus Solve(float dt = 0) {
        result = input;
        AeGraphPose p{sizeof(p), static_cast<uint32_t>(bones.size()), bones.data(), result.data()};
        return ApplyEyeFocus(p, settings, state, dt);
    }
    std::array<double, 3> Sight(int side) const {
        const auto head = MatrixOf(result[0]);
        const auto parent = side == 0 ? Product(head, MatrixOf(result[1])) : head;
        const auto eye = Product(parent, MatrixOf(result[2 + side]));
        std::array<double, 3> out{};
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j)
                out[i] += eye[i][j] * settings.optical[side][j];
        return out;
    }
    double Yaw(int side) const {
        const auto direction = Sight(side);
        return std::atan2(direction[0], direction[2]) * 180 / std::numbers::pi;
    }
    void ExpectNothingElseChanged() const {
        for (const int i : {0, 1, 4, 5})
            EXPECT_EQ(std::memcmp(&input[i], &result[i], sizeof(AeBoneTransform)), 0);
        for (const int i : {2, 3}) {
            EXPECT_EQ(std::memcmp(input[i].position, result[i].position, sizeof(input[i].position)), 0);
            EXPECT_EQ(std::memcmp(input[i].scale, result[i].scale, sizeof(input[i].scale)), 0);
        }
    }
};

TEST(MotionRigEye, NearVergenceIsBoundedAndFarTargetStillIntersects) {
    EyeRig rig;
    ASSERT_EQ(rig.Solve(), SolveStatus::Applied);
    EXPECT_NEAR(rig.Yaw(0), std::atan2(.032, 2) * 180 / std::numbers::pi, 1e-4);
    EXPECT_NEAR(rig.Yaw(1), -rig.Yaw(0), 1e-4);
    rig.input[4].position[2] = 0.10F;
    rig.settings.response = 0;
    ASSERT_EQ(rig.Solve(1.0F / 60), SolveStatus::Clamped);
    EXPECT_NEAR(rig.Yaw(0), 6, .05);
    EXPECT_NEAR(rig.Yaw(1), -6, .05);
    rig.settings.convergenceDegrees = 0;
    ASSERT_EQ(rig.Solve(1.0F / 60), SolveStatus::Applied);
    EXPECT_NEAR(rig.Yaw(0), 0, 1e-4);
    EXPECT_NEAR(rig.Yaw(1), 0, 1e-4);
    rig.ExpectNothingElseChanged();
}

TEST(MotionRigEye, SolvesIndependentOpticalAxesAfterHeadAndSocketMove) {
    EyeRig rig;
    const float h = std::sin(std::numbers::pi_v<float> / 12), w = std::cos(std::numbers::pi_v<float> / 12);
    rig.input[0].rotation[1] = h; rig.input[0].rotation[3] = w;
    rig.input[1].rotation[0] = h; rig.input[1].rotation[3] = w;
    rig.settings.optical[0][0] = 1; rig.settings.optical[0][2] = 0;
    rig.settings.optical[1][1] = -1; rig.settings.optical[1][2] = 0;
    rig.settings.convergenceDegrees = 0;
    rig.input[4].position[0] = 1;
    rig.input[4].position[2] = std::sqrt(3.0F);
    ASSERT_EQ(rig.Solve(), SolveStatus::Applied);
    EXPECT_NEAR(rig.Yaw(0), 30, 1e-4);
    EXPECT_NEAR(rig.Yaw(1), 30, 1e-4);
    EXPECT_NEAR(rig.Sight(0)[1], 0, 1e-5);
    EXPECT_NEAR(rig.Sight(1)[1], 0, 1e-5);
    rig.ExpectNothingElseChanged();
}

TEST(MotionRigEye, LimitsEasesHoldsAndReturnsToIncomingEyesWithoutSnap) {
    EyeRig rig;
    rig.settings.convergenceDegrees = 0;
    ASSERT_EQ(rig.Solve(), SolveStatus::Applied);
    rig.input[4].position[0] = 10;
    rig.input[4].position[1] = 10;
    rig.input[4].position[2] = 3;
    ASSERT_EQ(rig.Solve(0), SolveStatus::Clamped);
    EXPECT_NEAR(rig.Yaw(0), 0, 1e-4);
    ASSERT_EQ(rig.Solve(1.0F / 60), SolveStatus::Clamped);
    EXPECT_GT(rig.Yaw(0), 1);
    EXPECT_LT(rig.Yaw(0), 30);
    for (int i = 0; i < 90; ++i)
        ASSERT_EQ(rig.Solve(1.0F / 60), SolveStatus::Clamped);
    EXPECT_NEAR(rig.Yaw(0), 30, .02);
    EXPECT_NEAR(rig.Sight(0)[1], std::sin(20 * std::numbers::pi / 180), .002);
    rig.input[4].position[0] = rig.input[4].position[1] = 0;
    rig.input[4].position[2] = -1;
    ASSERT_EQ(rig.Solve(0), SolveStatus::Clamped);
    EXPECT_NEAR(rig.Yaw(0), 30, .02);
    ASSERT_EQ(rig.Solve(1.0F / 60), SolveStatus::Clamped);
    EXPECT_GT(rig.Yaw(0), 1);
    EXPECT_LT(rig.Yaw(0), 29);
    for (int i = 0; i < 90; ++i)
        ASSERT_EQ(rig.Solve(1.0F / 60), SolveStatus::Clamped);
    EXPECT_EQ(std::memcmp(rig.input.data(), rig.result.data(), sizeof(rig.input)), 0);
    rig.state = {};
    rig.input[4].position[2] = 0;
    ASSERT_EQ(rig.Solve(), SolveStatus::Clamped);
    EXPECT_EQ(std::memcmp(rig.input.data(), rig.result.data(), sizeof(rig.input)), 0);
}

TEST(MotionRigEye, MissingOrUnsafeBindingsAndZeroWeightPassThrough) {
    EyeRig rig;
    ASSERT_EQ(rig.Solve(), SolveStatus::Applied);
    rig.settings.eye[1] = "absent";
    EXPECT_EQ(rig.Solve(), SolveStatus::MissingBone);
    EXPECT_FALSE(rig.state.ready);
    EXPECT_EQ(std::memcmp(rig.input.data(), rig.result.data(), sizeof(rig.input)), 0);
    rig.settings.eye[1] = "eye_r";
    rig.bones[4].parent = 0;
    EXPECT_EQ(rig.Solve(), SolveStatus::InvalidSkeleton);
    EXPECT_EQ(std::memcmp(rig.input.data(), rig.result.data(), sizeof(rig.input)), 0);
    rig.bones[4].parent = -1;
    rig.bones[3].parent = 2;
    EXPECT_EQ(rig.Solve(), SolveStatus::InvalidSkeleton);
    rig.bones[3].parent = 0;
    rig.settings.weight = 0;
    EXPECT_EQ(rig.Solve(), SolveStatus::Disabled);
    EXPECT_EQ(std::memcmp(rig.input.data(), rig.result.data(), sizeof(rig.input)), 0);
    rig.settings.weight = 1;
    rig.settings.optical[1][2] = std::numeric_limits<float>::quiet_NaN();
    EXPECT_EQ(rig.Solve(), SolveStatus::InvalidSettings);
    EXPECT_EQ(std::memcmp(rig.input.data(), rig.result.data(), sizeof(rig.input)), 0);
}
} // namespace
} // namespace AE::MotionRig
