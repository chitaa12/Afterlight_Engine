// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#include <gtest/gtest.h>

#include "../Modules/Library/Internal/posedrive_preview_trajectory.h"

#include <limits>

namespace AE::PoseDrive {
namespace {

class MovingClip final : public PoseClip {
public:
    explicit MovingClip(std::string rootName = "Hips") { bones[1].name = std::move(rootName); }
    const std::string& Id() const noexcept override { return id; }
    double Duration() const noexcept override { return 2.0; }
    bool Skeletal() const noexcept override { return true; }
    bool Conformed() const noexcept override { return false; }
    const std::vector<ClipBone>& Bones() const noexcept override { return bones; }
    bool SampleLocal(double time, bool looping, std::vector<LocalTransform>& out) const override {
        if (looping) time -= 2.0 * std::floor(time / 2.0);
        time = std::clamp(time, 0.0, 2.0);
        out.assign(2U, LocalTransform{});
        out[0].position.z = static_cast<float>(2.0 * time);
        out[1].position.z = 0.5F;
        return true;
    }
private:
    std::string id{"Walk"};
    std::vector<ClipBone> bones{{"Track", -1, {}}, {"Hips", 0, {}}};
};

PoseSchema SchemaOf(ChannelKind kind, std::vector<float> offsets) {
    PoseSchema schema;
    schema.rootJoint = "Hips";
    FeatureChannel channel;
    channel.kind = kind;
    channel.offsetsSeconds = std::move(offsets);
    schema.channels.push_back(std::move(channel));
    return schema;
}

TEST(PreviewTrajectoryTest, PathMarkersAndFacingAreIndependentLineGeometry) {
    const auto lines = DrawPreviewTrajectory({
        {-0.5, 0.0F, -1.0F, true, std::nullopt},
        {0.0, 0.0F, 0.0F, true, std::nullopt},
        {0.5, 0.0F, 1.0F, false, std::array{0.0F, 1.0F}},
    });
    const auto dashCount = std::count_if(lines.begin(), lines.end(), [](const AeViewLine& line) {
        return line.width == 1.5F && line.from[2] < 0.0F;
    });
    EXPECT_GE(dashCount, 4);
    EXPECT_TRUE(std::any_of(lines.begin(), lines.end(), [](const AeViewLine& line) {
        return line.width == 1.6F && std::fabs(line.to[2] - 1.16F) < 0.001F;
    }));
}

TEST(PreviewTrajectoryTest, UsesSchemaRootAndCarriesAForwardSampleAcrossALoop) {
    const MovingClip clip;
    const auto schema = SchemaOf(ChannelKind::TrajectoryPosition, {0.25F, 0.25F, std::numeric_limits<float>::quiet_NaN()});
    const auto lines = PreviewTrajectory(clip, schema, 1.9, true);
    ASSERT_EQ(lines.size(), 6U);
    EXPECT_NEAR(lines.front().from[2], 0.5F, 0.001F);
    EXPECT_NEAR(lines.front().to[2], 1.0F, 0.001F);
    EXPECT_FLOAT_EQ(lines.front().width, 2.1F);
}

TEST(PreviewTrajectoryTest, StarterSchemaAndRetargetedHipsUseTheSameTrajectory) {
    const auto schema = SchemaOf(ChannelKind::TrajectoryPosition, {0.25F});
    const auto original = PreviewTrajectory(MovingClip{}, schema, 1.9, true);
    const auto retargeted = PreviewTrajectory(MovingClip{"AE_Hips_CE"}, schema, 1.9, true);
    ASSERT_FALSE(original.empty());
    ASSERT_EQ(original.size(), retargeted.size());
    for (std::size_t i = 0; i < original.size(); ++i) {
        EXPECT_FLOAT_EQ(original[i].from[2], retargeted[i].from[2]);
        EXPECT_FLOAT_EQ(original[i].to[2], retargeted[i].to[2]);
    }
}

TEST(PreviewTrajectoryTest, FacingOnlyHasNoExtraPathAndMirrorsWithPreview) {
    const MovingClip clip;
    const auto schema = SchemaOf(ChannelKind::TrajectoryFacing, {0.25F});
    const auto lines = PreviewTrajectory(clip, schema, 0.5, false, 2.0F, false, true);
    ASSERT_EQ(lines.size(), 3U);
    EXPECT_FLOAT_EQ(lines[0].from[0], 2.0F);
    EXPECT_NEAR(lines[0].from[2], -1.0F, 0.001F);
    EXPECT_NEAR(lines[0].to[2], -1.16F, 0.001F);
}

TEST(PreviewTrajectoryTest, ComparisonRailsUseDifferentWidthsAndPatternsWithoutMovingTheCorner) {
    const std::vector<PreviewTrajectorySample> turn{
        {0.0, 0.0F, 0.0F, true, {}},
        {0.5, 0.0F, 1.0F, true, {}},
        {1.0, 1.0F, 1.0F, true, {}},
    };
    const auto query = DrawPreviewTrajectory(turn, 0.0F, TrajectoryInk::Query);
    const auto continuing = DrawPreviewTrajectory(turn, 0.0F, TrajectoryInk::Continuing);
    const auto selected = DrawPreviewTrajectory(turn, 0.0F, TrajectoryInk::Selected);
    ASSERT_GE(query.size(), 2U);
    ASSERT_GE(selected.size(), 2U);
    ASSERT_GE(continuing.size(), 3U);
    EXPECT_LT(query[0].width, selected[0].width);
    EXPECT_LT(selected[0].width, continuing[0].width);
    EXPECT_FLOAT_EQ(query[0].to[0], 0.0F);
    EXPECT_FLOAT_EQ(query[0].to[2], 1.0F);
    EXPECT_FLOAT_EQ(query[1].from[0], 0.0F);
    EXPECT_FLOAT_EQ(query[1].from[2], 1.0F);
    EXPECT_FLOAT_EQ(selected[1].from[2], query[1].from[2]);
    EXPECT_GT(continuing[1].from[2], continuing[0].to[2]);
}

TEST(PreviewTrajectoryTest, MissingRootOrTrajectoryChannelsDrawNothing) {
    const MovingClip clip;
    auto schema = SchemaOf(ChannelKind::JointPosition, {0.25F});
    EXPECT_TRUE(PreviewTrajectory(clip, schema, 0.5, false).empty());
    schema.channels[0].kind = ChannelKind::TrajectoryPosition;
    schema.rootJoint = "Missing";
    EXPECT_TRUE(PreviewTrajectory(clip, schema, 0.5, false).empty());
}

} // namespace
} // namespace AE::PoseDrive
