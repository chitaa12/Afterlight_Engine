// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "posedrive_mirror_table.h"

#include "posedrive_build_key.h"
#include "posedrive_test_clip.h"

#include <array>
#include <cmath>
#include <filesystem>
#include <string>
#include <vector>

#include <gtest/gtest.h>

namespace AE::PoseDrive {
namespace {

using Testing::PlainClip;

#define SKIP_WITHOUT_RUST()                                  \
    if (!Native::IsAvailable()) {                            \
        GTEST_SKIP() << "the Rust core is not in this build"; \
    }

/// Three seconds: the Hips walk along +z, the left foot (x = +0.2) swings forward along z while the right foot (x = -0.2)
/// stays put under the Hips.
PlainClip StrideClip() {
    PlainClip clip;
    clip.clipId = "stride";
    clip.durationSeconds = 3.0;
    clip.conformed = true;
    clip.rest = {Testing::RestBone{"Hips", -1, {0.0F, 1.0F, 0.0F}, {}, {1.0F, 1.0F, 1.0F}},
                 Testing::RestBone{"LeftFoot", 0, {0.2F, -0.9F, 0.0F}, {}, {1.0F, 1.0F, 1.0F}},
                 Testing::RestBone{"RightFoot", 0, {-0.2F, -0.9F, 0.0F}, {}, {1.0F, 1.0F, 1.0F}}};
    const LocalTransform hipsStart{{0.0F, 1.0F, 0.0F}, {}, {1.0F, 1.0F, 1.0F}};
    const LocalTransform hipsEnd{{0.0F, 1.0F, 3.0F}, {}, {1.0F, 1.0F, 1.0F}};
    const LocalTransform footStart{{0.2F, -0.9F, 0.0F}, {}, {1.0F, 1.0F, 1.0F}};
    const LocalTransform footEnd{{0.2F, -0.9F, 0.6F}, {}, {1.0F, 1.0F, 1.0F}};
    clip.bones = {Testing::Track{"Hips", {{0.0, hipsStart}, {3.0, hipsEnd}}},
                  Testing::Track{"LeftFoot", {{0.0, footStart}, {3.0, footEnd}}}};
    return clip;
}

PoseSchema FootSchema() {
    PoseSchema schema;
    schema.id = "mirror";
    schema.sampleRate = 30.0F;
    schema.rootJoint = "Hips";
    schema.tags = {"early", "late"};
    FeatureChannel foot;
    foot.id = "foot";
    foot.kind = ChannelKind::JointPosition;
    foot.joint = "LeftFoot";
    schema.channels = {foot};
    return schema;
}

MirrorTable FeetTable() {
    MirrorTable table;
    table.pairs = {MirrorPair{"LeftFoot", "RightFoot"}};
    return table;
}

BuildOptions Fixed(const MirrorTable* table = nullptr) {
    BuildOptions options;
    options.index = IndexChoice::Linear;
    options.mirror = table;
    return options;
}

TEST(PoseDriveMirrorTableTest, ValidationNamesTheBadPair) {
    std::string problem;
    EXPECT_TRUE(ValidateMirrorTable(FeetTable(), problem));
    MirrorTable table = FeetTable();
    table.pairs.push_back(MirrorPair{"LeftFoot", "LeftHand"});
    EXPECT_FALSE(ValidateMirrorTable(table, problem));
    EXPECT_NE(problem.find("LeftFoot"), std::string::npos);
    table.pairs = {MirrorPair{"Head", "Head"}};
    EXPECT_FALSE(ValidateMirrorTable(table, problem));
    table.pairs = {MirrorPair{"", "RightFoot"}};
    EXPECT_FALSE(ValidateMirrorTable(table, problem));
}

TEST(PoseDriveMirrorTableTest, PartnersSwapAndCentreJointsStay) {
    const MirrorTable table = FeetTable();
    EXPECT_EQ(MirrorPartner(table, "LeftFoot"), "RightFoot");
    EXPECT_EQ(MirrorPartner(table, "RightFoot"), "LeftFoot");
    EXPECT_EQ(MirrorPartner(table, "Head"), "Head");
}

TEST(PoseDriveMirrorTableTest, TheTableRoundTripsThroughJsonAndRefusesBadJson) {
    MirrorTable table = FeetTable();
    table.axis = MirrorAxis::Z;
    MirrorTable back;
    std::string problem;
    ASSERT_TRUE(ParseMirrorTable(SerializeMirrorTable(table), back, problem)) << problem;
    EXPECT_EQ(back.axis, MirrorAxis::Z);
    ASSERT_EQ(back.pairs.size(), 1U);
    EXPECT_EQ(back.pairs[0].right, "RightFoot");
    EXPECT_FALSE(ParseMirrorTable("{\"axis\":\"y\",\"pairs\":[]}", back, problem));
    EXPECT_FALSE(ParseMirrorTable("{\"axis\":\"x\",\"pairs\":[],\"extra\":1}", back, problem));
    EXPECT_FALSE(ParseMirrorTable("{\"axis\":\"x\",\"pairs\":[{\"left\":\"A\"}]}", back, problem));
    EXPECT_FALSE(ParseMirrorTable("not json", back, problem));
}

TEST(PoseDriveMirrorTableTest, PreviewSwapsPairedBonesThenReflectsTheMirrorPlane) {
    const std::vector<ClipBone> bones{
        ClipBone{"Hips", -1, {}}, ClipBone{"LeftFoot", 0, {}}, ClipBone{"RightFoot", 0, {}}};
    std::vector<Api::PosedJoint> pose{{1.0F, 0.0F, 2.0F, -1}, {2.0F, 1.0F, 3.0F, 0}, {-4.0F, 1.0F, 5.0F, 0}};
    const std::array<std::pair<std::string, std::string>, 1> pairs{{{"LeftFoot", "RightFoot"}}};
    Api::MirrorPreviewPose(pose, bones, pairs, true);
    EXPECT_FLOAT_EQ(pose[0].x, -1.0F);
    EXPECT_FLOAT_EQ(pose[1].x, 4.0F);
    EXPECT_FLOAT_EQ(pose[1].z, 5.0F);
    EXPECT_FLOAT_EQ(pose[2].x, -2.0F);
    EXPECT_FLOAT_EQ(pose[2].z, 3.0F);
    pose = {{1.0F, 0.0F, 2.0F, -1}, {2.0F, 1.0F, 3.0F, 0}, {-4.0F, 1.0F, 5.0F, 0}};
    Api::MirrorPreviewPose(pose, bones, pairs, false);
    EXPECT_FLOAT_EQ(pose[1].x, -4.0F);
    EXPECT_FLOAT_EQ(pose[1].z, -5.0F);
    EXPECT_FLOAT_EQ(pose[2].x, 2.0F);
    EXPECT_FLOAT_EQ(pose[2].z, -3.0F);

    const std::array<std::pair<std::string, std::string>, 1> absent{{{"LeftFoot", "Tail"}}};
    Api::MirrorPreviewPose(pose, bones, absent, false);
    EXPECT_FLOAT_EQ(pose[0].x, 1.0F);
    EXPECT_FLOAT_EQ(pose[1].x, -4.0F);
    EXPECT_FLOAT_EQ(pose[2].x, 2.0F);
    std::vector<Api::PosedJoint> incomplete(1U);
    Api::MirrorPreviewPose(incomplete, bones, pairs, true);
    EXPECT_EQ(incomplete[0].x, 0.0F);
}

TEST(PoseDriveMirrorTableTest, ReflectingASampledClipFlipsPositionsFacingAndRotation) {
    SampledClip sampled;
    sampled.rootPosition = {1.0F, 2.0F, 3.0F};
    sampled.rootForward = {0.6F, 0.8F};
    sampled.jointPosition = {0.2F, -0.9F, 0.5F};
    sampled.jointRotation = {0.1F, 0.2F, 0.3F, 0.9F};
    SampledClip z = sampled;
    MirrorSampled(sampled, MirrorAxis::X);
    EXPECT_EQ(sampled.rootPosition, (std::vector<float>{-1.0F, 2.0F, 3.0F}));
    EXPECT_EQ(sampled.rootForward, (std::vector<float>{-0.6F, 0.8F}));
    EXPECT_EQ(sampled.jointPosition, (std::vector<float>{-0.2F, -0.9F, 0.5F}));
    EXPECT_EQ(sampled.jointRotation, (std::vector<float>{0.1F, -0.2F, -0.3F, 0.9F}));
    MirrorSampled(z, MirrorAxis::Z);
    EXPECT_EQ(z.rootPosition, (std::vector<float>{1.0F, 2.0F, -3.0F}));
    EXPECT_EQ(z.rootForward, (std::vector<float>{0.6F, -0.8F}));
    EXPECT_EQ(z.jointRotation, (std::vector<float>{-0.1F, -0.2F, 0.3F, 0.9F}));
}

TEST(PoseDriveMirrorTableTest, TheMirroredCopyReadsTheOtherFootAndIsFlagged) {
    SKIP_WITHOUT_RUST();
    const PlainClip clip = StrideClip();
    const MirrorTable table = FeetTable();
    BuildClip entry{&clip, true, 0U, {}};
    entry.addMirrored = true;
    const std::vector<BuildClip> clips{entry};
    PoseDatabase database;
    const BuildResult result = BuildPoseDatabase(FootSchema(), clips, Fixed(&table), database);
    ASSERT_TRUE(result.IsOk()) << result.message;
    ASSERT_EQ(database.Clips().size(), 2U);
    EXPECT_FALSE(database.Clips()[0].mirrored);
    EXPECT_TRUE(database.Clips()[1].mirrored);
    EXPECT_EQ(database.Clips()[1].id, "stride");
    EXPECT_EQ(database.Clips()[1].speed, 1.0F);

    // Dimension 2 is the foot's z in the root frame: it swings in the original and stays put in the mirrored copy
    // (the right foot never moves).
    float originalMin = 1.0e9F;
    float originalMax = -1.0e9F;
    float mirroredMin = 1.0e9F;
    float mirroredMax = -1.0e9F;
    std::vector<float> row(database.Dimensions());
    for (std::uint32_t i = 0U; i < database.SampleCount(); ++i) {
        ASSERT_TRUE(database.ReadRow(i, row));
        float& low = database.Sample(i).clip == 0U ? originalMin : mirroredMin;
        float& high = database.Sample(i).clip == 0U ? originalMax : mirroredMax;
        low = std::min(low, row[2]);
        high = std::max(high, row[2]);
    }
    EXPECT_GT(originalMax - originalMin, 0.5F);
    EXPECT_LT(mirroredMax - mirroredMin, 1.0e-4F);
}

TEST(PoseDriveMirrorTableTest, ASymmetricCharacterMirrorsToItself) {
    SKIP_WITHOUT_RUST();
    PlainClip clip = StrideClip();
    // Both feet swing alike, one on each side of the centre line.
    clip.bones.push_back(Testing::Track{"RightFoot", {{0.0, LocalTransform{{-0.2F, -0.9F, 0.0F}, {}, {1.0F, 1.0F, 1.0F}}},
                                                       {3.0, LocalTransform{{-0.2F, -0.9F, 0.6F}, {}, {1.0F, 1.0F, 1.0F}}}}});
    const MirrorTable table = FeetTable();
    BuildClip entry{&clip, true, 0U, {}};
    entry.addMirrored = true;
    const std::vector<BuildClip> clips{entry};
    PoseDatabase database;
    ASSERT_TRUE(BuildPoseDatabase(FootSchema(), clips, Fixed(&table), database).IsOk());
    const std::uint32_t half = database.SampleCount() / 2U;
    ASSERT_EQ(half * 2U, database.SampleCount());
    std::vector<float> first(database.Dimensions());
    std::vector<float> second(database.Dimensions());
    for (std::uint32_t i = 0U; i < half; ++i) {
        ASSERT_TRUE(database.ReadRow(i, first));
        ASSERT_TRUE(database.ReadRow(half + i, second));
        for (std::size_t d = 0U; d < first.size(); ++d) {
            EXPECT_NEAR(first[d], second[d], 1.0e-4F) << i << " " << d;
        }
    }
}

TEST(PoseDriveMirrorTableTest, ATimeWarpedCopyIsShorterFlaggedAndKeepsItsTagsInSourceTime) {
    SKIP_WITHOUT_RUST();
    const PlainClip clip = StrideClip();
    BuildClip entry{&clip, false, 0U, {TagRange{0.0F, 1.0F, 1U}}};
    entry.timeWarps = {2.0F};
    const std::vector<BuildClip> clips{entry};
    PoseDatabase database;
    const BuildResult result = BuildPoseDatabase(FootSchema(), clips, Fixed(), database);
    ASSERT_TRUE(result.IsOk()) << result.message;
    ASSERT_EQ(database.Clips().size(), 2U);
    EXPECT_EQ(database.Clips()[1].speed, 2.0F);
    EXPECT_FALSE(database.Clips()[1].mirrored);

    std::uint32_t plainRows = 0U;
    std::uint32_t warpedRows = 0U;
    float warpedLast = 0.0F;
    std::uint32_t warpedTagged = 0U;
    for (std::uint32_t i = 0U; i < database.SampleCount(); ++i) {
        const DatabaseSample sample = database.Sample(i);
        if (sample.clip == 0U) {
            ++plainRows;
        } else {
            ++warpedRows;
            warpedLast = std::max(warpedLast, sample.time);
            warpedTagged += (sample.tags & 1U) != 0U ? 1U : 0U;
        }
    }
    EXPECT_GT(plainRows, warpedRows);
    EXPECT_LT(warpedLast, 1.6F);
    // Source seconds 0 to 1 are warped seconds 0 to 0.5: 16 rows at 30 Hz.
    EXPECT_EQ(warpedTagged, 16U);
}

TEST(PoseDriveMirrorTableTest, CopiesNeedAWorkingRequest) {
    SKIP_WITHOUT_RUST();
    const PlainClip clip = StrideClip();
    PoseDatabase database;
    BuildClip wantsMirror{&clip, true, 0U, {}};
    wantsMirror.addMirrored = true;
    EXPECT_EQ(BuildPoseDatabase(FootSchema(), std::vector<BuildClip>{wantsMirror}, Fixed(), database).code, BuildCode::InvalidCopies);

    MirrorTable rootPaired;
    rootPaired.pairs = {MirrorPair{"Hips", "LeftFoot"}};
    EXPECT_EQ(BuildPoseDatabase(FootSchema(), std::vector<BuildClip>{wantsMirror}, Fixed(&rootPaired), database).code,
              BuildCode::InvalidCopies);

    for (const float warp : {0.1F, 5.0F, 1.0F}) {
        BuildClip warped{&clip, true, 0U, {}};
        warped.timeWarps = {warp};
        EXPECT_EQ(BuildPoseDatabase(FootSchema(), std::vector<BuildClip>{warped}, Fixed(), database).code, BuildCode::InvalidCopies) << warp;
    }
    BuildClip repeated{&clip, true, 0U, {}};
    repeated.timeWarps = {2.0F, 2.0F};
    EXPECT_EQ(BuildPoseDatabase(FootSchema(), std::vector<BuildClip>{repeated}, Fixed(), database).code, BuildCode::InvalidCopies);

    MirrorTable missing;
    missing.pairs = {MirrorPair{"LeftFoot", "Tail"}};
    EXPECT_EQ(BuildPoseDatabase(FootSchema(), std::vector<BuildClip>{wantsMirror}, Fixed(&missing), database).code, BuildCode::MissingJoint);
}

TEST(PoseDriveMirrorTableTest, TheFlagsSurviveSavingAndTheKeyCoversTheCopies) {
    SKIP_WITHOUT_RUST();
    const PlainClip clip = StrideClip();
    const MirrorTable table = FeetTable();
    BuildClip entry{&clip, true, 0U, {}};
    entry.addMirrored = true;
    entry.timeWarps = {0.5F};
    const std::vector<BuildClip> clips{entry};
    PoseDatabase database;
    ASSERT_TRUE(BuildPoseDatabase(FootSchema(), clips, Fixed(&table), database).IsOk());
    ASSERT_EQ(database.Clips().size(), 4U);

    const std::filesystem::path path = std::filesystem::temp_directory_path() / "posedrive_mirror.pddb";
    ASSERT_TRUE(database.Save(path).IsOk());
    PoseDatabase loaded;
    const DatabaseResult read = PoseDatabase::Load(path, loaded);
    std::filesystem::remove(path);
    ASSERT_TRUE(read.IsOk()) << read.message;
    ASSERT_EQ(loaded.Clips().size(), 4U);
    EXPECT_EQ(loaded.Clips(), database.Clips());
    EXPECT_TRUE(loaded.Clips()[2].mirrored);
    EXPECT_EQ(loaded.Clips()[3].speed, 0.5F);

    const BuildKeyResult key = ComputeBuildKey(FootSchema(), Fixed(&table), clips);
    ASSERT_TRUE(key.ok) << key.problem;
    EXPECT_EQ(key.key, database.BuildKey());
    BuildClip plain{&clip, true, 0U, {}};
    EXPECT_NE(key.key, ComputeBuildKey(FootSchema(), Fixed(&table), std::vector<BuildClip>{plain}).key);
}

TEST(PoseDriveMirrorTableTest, AnUpdateRefusesCopiesAndKeepsTheOnesItHolds) {
    SKIP_WITHOUT_RUST();
    const PlainClip clip = StrideClip();
    PlainClip other = StrideClip();
    other.clipId = "other";
    const MirrorTable table = FeetTable();
    BuildClip entry{&clip, true, 0U, {}};
    entry.addMirrored = true;
    PoseDatabase base;
    ASSERT_TRUE(BuildPoseDatabase(FootSchema(), std::vector<BuildClip>{entry}, Fixed(&table), base).IsOk());

    BuildClip wants{&other, true, 0U, {}};
    wants.addMirrored = true;
    PoseDatabase updated;
    EXPECT_EQ(UpdatePoseDatabase(base, std::vector<BuildClip>{wants}, {}, Fixed(&table), updated).code, BuildCode::InvalidCopies);

    BuildClip plain{&other, true, 0U, {}};
    ASSERT_TRUE(UpdatePoseDatabase(base, std::vector<BuildClip>{plain}, {}, Fixed(), updated).IsOk());
    ASSERT_EQ(updated.Clips().size(), 3U);
    EXPECT_TRUE(updated.Clips()[1].mirrored);
    const std::vector<std::string> removeIds{"stride"};
    PoseDatabase removed;
    ASSERT_TRUE(UpdatePoseDatabase(updated, {}, removeIds, Fixed(), removed).IsOk());
    ASSERT_EQ(removed.Clips().size(), 1U);
    EXPECT_EQ(removed.Clips()[0].id, "other");
}

} // namespace
} // namespace AE::PoseDrive
