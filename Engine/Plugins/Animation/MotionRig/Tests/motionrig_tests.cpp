// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#include "motionrig.h"
#include <array>
#include <cmath>
#include <cstring>
#include <gtest/gtest.h>
#include <limits>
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
    std::array<AeGraphPoseBone, 4> bones{{{"upperarm_l", -1}, {"lowerarm_l", 0}, {"hand_l", 1}, {"head", -1}}};
    std::array<AeBoneTransform, 4> local{{{{0, 0, 0}, {0, 0, 0, 1}, {1, 1, 1}},
                                          {{1, 0, 0}, {0, 0, 0, 1}, {1, 1, 1}},
                                          {{1, 0, 0}, {0, 0, 0, 1}, {1, 1, 1}},
                                          {{0, 0, 0}, {0, 0, 0, 1}, {1, 1, 1}}}};
    ArmSettings settings;
    Rig() {
        settings.target[0] = 1;
        settings.target[1] = 1;
        settings.target[2] = 0;
        settings.pole[0] = 0;
        settings.pole[1] = 1;
    }
    SolveStatus Solve() {
        AeGraphPose p{sizeof(p), 4, bones.data(), local.data()};
        return ApplyArm(p, settings);
    }
    Matrix Hand() const { return Product(Product(MatrixOf(local[0]), MatrixOf(local[1])), MatrixOf(local[2])); }
    void ExpectTarget(double x, double y, double z) const {
        const auto hand = Hand();
        EXPECT_NEAR(hand[0][3], x, 1e-4);
        EXPECT_NEAR(hand[1][3], y, 1e-4);
        EXPECT_NEAR(hand[2][3], z, 1e-4);
    }
};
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
} // namespace
} // namespace AE::MotionRig
