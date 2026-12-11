// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "posedrive_feature_vector.h"

#include "posedrive_test_clip.h"

#include <cmath>
#include <string>
#include <vector>

#include <gtest/gtest.h>

namespace AE::PoseDrive {
namespace {

using Testing::PlainClip;

/// Three seconds: the Hips walk along +z at one metre per second, the LeftFoot hangs 0.2 m to the side.
PlainClip WalkClip() {
    PlainClip clip;
    clip.clipId = "walk";
    clip.durationSeconds = 3.0;
    clip.rest = {Testing::RestBone{"Hips", -1, {0.0F, 1.0F, 0.0F}, {}, {1.0F, 1.0F, 1.0F}},
                 Testing::RestBone{"LeftFoot", 0, {0.2F, -0.9F, 0.0F}, {}, {1.0F, 1.0F, 1.0F}}};
    const LocalTransform start{{0.0F, 1.0F, 0.0F}, {}, {1.0F, 1.0F, 1.0F}};
    const LocalTransform end{{0.0F, 1.0F, 3.0F}, {}, {1.0F, 1.0F, 1.0F}};
    clip.bones = {Testing::Track{"Hips", {{0.0, start}, {3.0, end}}}};
    return clip;
}

PoseSchema Schema(const ChannelKind kind) {
    PoseSchema schema;
    schema.id = "fv";
    schema.sampleRate = 10.0F;
    schema.rootJoint = "Hips";
    FeatureChannel channel;
    channel.id = "c";
    channel.kind = kind;
    channel.joint = ChannelKindUsesJoint(kind) ? "LeftFoot" : "";
    if (kind == ChannelKind::JointDistance) {
        channel.otherJoint = "Hips";
    }
    schema.channels = {channel};
    return schema;
}

TEST(PoseDriveFeatureVectorTest, SampleCountsDoNotRepeatTheSeamOfALoop) {
    EXPECT_EQ(SampleCountFor(3.0, 10.0F, false), 31U);
    EXPECT_EQ(SampleCountFor(3.0, 10.0F, true), 30U);
    EXPECT_EQ(SampleCountFor(0.0, 10.0F, true), 1U);
}

TEST(PoseDriveFeatureVectorTest, TheRigNamesTheJointsAndSaysWhichIsMissing) {
    const PlainClip clip = WalkClip();
    CompiledSchema compiled;
    ASSERT_TRUE(CompilePoseSchema(Schema(ChannelKind::JointPosition), compiled).IsValid());
    ClipRig rig;
    std::string problem;
    ASSERT_TRUE(ResolveRig(clip, Schema(ChannelKind::JointPosition), compiled, rig, problem)) << problem;
    EXPECT_EQ(rig.rootBone, 0U);
    ASSERT_EQ(rig.jointBones.size(), 1U);
    EXPECT_EQ(rig.jointBones[0], 1U);

    PoseSchema other = Schema(ChannelKind::JointPosition);
    other.channels[0].joint = "Tail";
    CompiledSchema compiledOther;
    ASSERT_TRUE(CompilePoseSchema(other, compiledOther).IsValid());
    EXPECT_FALSE(ResolveRig(clip, other, compiledOther, rig, problem));
    EXPECT_NE(problem.find("Tail"), std::string::npos);
    other.rootJoint = "MissingRoot";
    EXPECT_FALSE(ResolveRig(clip, other, compiledOther, rig, problem));
    EXPECT_NE(problem.find("MissingRoot"), std::string::npos);
}

TEST(PoseDriveFeatureVectorTest, ExplicitBoneWinsAndAmbiguousOrMissingSlotIsNeverGuessed) {
    const auto schema = Schema(ChannelKind::JointPosition);
    CompiledSchema compiled;
    ASSERT_TRUE(CompilePoseSchema(schema, compiled).IsValid());
    auto clip = WalkClip();
    clip.rest[0].bone = "Root"; // never a fallback for a missing pelvis
    clip.rest[1].bone = "AE_Foot_LE";
    clip.rest.push_back(Testing::RestBone{"AEH_Hips_CE", 0, {}, {}, {}});
    ClipRig rig;
    std::string problem;
    EXPECT_FALSE(ResolveRig(clip, schema, compiled, rig, problem));
    clip.rest.push_back(Testing::RestBone{"AE_Hips_CE", 0, {}, {}, {}});
    ASSERT_TRUE(ResolveRig(clip, schema, compiled, rig, problem)) << problem;
    EXPECT_EQ(rig.rootBone, 3U);
    clip.rest.push_back(Testing::RestBone{"pelvis", 0, {}, {}, {}});
    EXPECT_FALSE(ResolveRig(clip, schema, compiled, rig, problem));
    EXPECT_NE(problem.find("AE_Hips_CE"), std::string::npos);
    EXPECT_NE(problem.find("pelvis"), std::string::npos);
    clip.rest.push_back(Testing::RestBone{"Hips", 0, {}, {}, {}});
    ASSERT_TRUE(ResolveRig(clip, schema, compiled, rig, problem)) << problem;
    EXPECT_EQ(rig.rootBone, 5U);
    clip.rest[1].bone = "AE_Foot_RE"; // wrong side
    clip.rest.push_back(Testing::RestBone{"AEI_Foot_LE", 0, {}, {}, {}});
    clip.rest.push_back(Testing::RestBone{"AES_Foot_LE", 0, {}, {}, {}});
    EXPECT_FALSE(ResolveRig(clip, schema, compiled, rig, problem));
    EXPECT_NE(problem.find("LeftFoot"), std::string::npos);
}

TEST(PoseDriveFeatureVectorTest, SamplingGivesTheRootAndJointsAndOrientationsOnlyWhenAskedFor) {
    const PlainClip clip = WalkClip();
    for (const ChannelKind kind : {ChannelKind::JointPosition, ChannelKind::JointRotation}) {
        const PoseSchema schema = Schema(kind);
        CompiledSchema compiled;
        ASSERT_TRUE(CompilePoseSchema(schema, compiled).IsValid());
        ClipRig rig;
        std::string problem;
        ASSERT_TRUE(ResolveRig(clip, schema, compiled, rig, problem));
        const std::uint32_t count = SampleCountFor(clip.Duration(), schema.sampleRate, false);
        std::vector<WorldBone> world;
        SampledClip sampled;
        const SampleOutcome outcome = SampleClip(clip, schema, compiled, rig, false, count, world, sampled);
        ASSERT_TRUE(outcome.ok) << outcome.problem;
        EXPECT_EQ(sampled.sampleCount, 31U);
        ASSERT_EQ(sampled.rootPosition.size(), 31U * 3U);
        ASSERT_EQ(sampled.rootForward.size(), 31U * 2U);
        ASSERT_EQ(sampled.jointPosition.size(), 31U * 3U);
        // The hips move 1 m/s along +z, facing +z; the foot is 0.2 m across and 0.9 m below.
        EXPECT_NEAR(sampled.rootPosition[10U * 3U + 2U], 1.0F, 1.0e-4F);
        EXPECT_NEAR(sampled.rootForward[10U * 2U + 1U], 1.0F, 1.0e-5F);
        EXPECT_NEAR(sampled.jointPosition[10U * 3U + 1U], 0.1F, 1.0e-4F);
        EXPECT_EQ(sampled.jointRotation.size(), kind == ChannelKind::JointRotation ? 31U * 4U : 0U);
        if (kind == ChannelKind::JointRotation) {
            EXPECT_NEAR(sampled.jointRotation[3], 1.0F, 1.0e-5F);   // no turn: w = 1
        }
        const Native::ClipSamples view = sampled.View(true);
        EXPECT_TRUE(view.looping);
        EXPECT_EQ(view.sampleCount, 31U);
        EXPECT_EQ(view.jointCount, 1U);
    }
}

TEST(PoseDriveFeatureVectorTest, AClipThatCannotBeSampledIsSaidSo) {
    PlainClip clip = WalkClip();
    // A non-finite root position cannot make a facing or a frame.
    clip.bones[0].samples[1].pose.position.z = std::nanf("");
    const PoseSchema schema = Schema(ChannelKind::JointPosition);
    CompiledSchema compiled;
    ASSERT_TRUE(CompilePoseSchema(schema, compiled).IsValid());
    ClipRig rig;
    std::string problem;
    ASSERT_TRUE(ResolveRig(clip, schema, compiled, rig, problem));
    std::vector<WorldBone> world;
    SampledClip sampled;
    const SampleOutcome outcome = SampleClip(clip, schema, compiled, rig, false, 31U, world, sampled);
    EXPECT_FALSE(outcome.ok);
    EXPECT_FALSE(outcome.problem.empty());
}

} // namespace
} // namespace AE::PoseDrive
