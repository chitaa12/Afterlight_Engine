// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "animation_clip_asset.h"
#include "animation_graph.h"
#include "animation_graph_component.h"
#include "skeleton_3d.h"

namespace AE::Scene {
namespace {

using Kind = AnimationGraphNodeKind;

/// A straight three-bone arm up the Y axis: Shoulder at the origin, Elbow 1 above, Hand 1 above that.
[[nodiscard]] Skeleton3DComponent Arm() {
    Skeleton3DComponent skeleton;
    SkeletonBone shoulder;
    shoulder.name = "Shoulder";
    SkeletonBone elbow;
    elbow.name = "Elbow";
    elbow.parentIndex = 0;
    elbow.localPosition = Math::Vector3{0.0F, 1.0F, 0.0F};
    SkeletonBone hand;
    hand.name = "Hand";
    hand.parentIndex = 1;
    hand.localPosition = Math::Vector3{0.0F, 1.0F, 0.0F};
    skeleton.bones = {shoulder, elbow, hand};
    return skeleton;
}

/// A one-second clip holding the arm's rest pose.
[[nodiscard]] Asset::AnimationClipAsset RestClip(const Skeleton3DComponent& skeleton) {
    Asset::AnimationClipAsset clip;
    clip.durationSeconds = 1.0;
    for (const SkeletonBone& bone : skeleton.bones) {
        Asset::AnimationAssetSample a;
        a.pose.position = bone.localPosition;
        Asset::AnimationAssetSample b = a;
        b.timeSeconds = 1.0;
        clip.bones.push_back(Asset::AnimationAssetBoneTrack{bone.name, {a, b}});
    }
    return clip;
}

[[nodiscard]] AnimationGraphNode Node(const std::uint32_t id, const Kind kind, std::vector<std::uint32_t> inputs) {
    AnimationGraphNode node;
    node.id = id;
    node.kind = kind;
    node.name = "Node" + std::to_string(id);
    node.inputs = std::move(inputs);
    return node;
}

/// Output <- modifier (id 2) <- Clip (id 3).
[[nodiscard]] AnimationGraphComponent Chain(const AnimationGraphNode& modifier) {
    AnimationGraphComponent graph;
    AnimationGraphNode clip = Node(3U, Kind::Clip, {});
    clip.clip = Asset::AssetGuid{7U};
    graph.nodes = {Node(1U, Kind::Output, {2U}), modifier, clip};
    return graph;
}

/// Where each bone is in the skeleton's space, from the pose the graph wrote.
[[nodiscard]] std::vector<Math::Vector3> GlobalPositions(const Skeleton3DComponent& skeleton) {
    std::vector<Math::Vector3> positions(skeleton.pose.size());
    std::vector<Math::Quaternion> rotations(skeleton.pose.size());
    for (std::size_t i = 0U; i < skeleton.pose.size(); ++i) {
        const std::int32_t parent = skeleton.bones[i].parentIndex;
        if (parent >= 0) {
            const auto p = static_cast<std::size_t>(parent);
            positions[i] = positions[p] + Math::RotateVector(rotations[p], skeleton.pose[i].position);
            rotations[i] = Math::Multiply(rotations[p], skeleton.pose[i].rotation);
        } else {
            positions[i] = skeleton.pose[i].position;
            rotations[i] = skeleton.pose[i].rotation;
        }
    }
    return positions;
}

class AnimationGraphBoneNodesTest : public ::testing::Test {
protected:
    Skeleton3DComponent skeleton = Arm();
    Asset::AnimationClipAsset clip = RestClip(skeleton);
    AnimationClipResolver clipFor = [this](const Asset::AssetGuid guid) -> const Asset::AnimationClipAsset* {
        return guid.value == 7U ? &clip : nullptr;
    };
    bool Step(AnimationGraphComponent& graph, const float seconds = 0.1F) {
        return StepSkeletalAnimationGraph(graph, clipFor, seconds, skeleton, AnimationDriverComponent{});
    }

    AnimationGraphComponent RearLookGraph() {
        skeleton.bones.resize(6U);
        for (std::size_t i = 0; i < skeleton.bones.size(); ++i) {
            auto& bone = skeleton.bones[i];
            bone.name = "Joint" + std::to_string(i);
            bone.parentIndex = i == 0U ? -1 : static_cast<std::int32_t>(i - 1U);
            bone.localPosition = i == 0U ? Math::Vector3{} : Math::Vector3{0, 1, 0};
            bone.localRotation = {};
        }
        clip = RestClip(skeleton);
        auto look = Node(2U, Kind::LookAt, {3U});
        look.bones = {"Joint5", "Joint2", "Joint3", "Joint4"};
        look.value = 1.0F;
        look.clampDegrees = 75.0F;
        SetRearTarget(look, 150.0F);
        return Chain(look);
    }

    static void SetRearTarget(AnimationGraphNode& look, const float degrees) {
        const float r = degrees * 0.017453292519943295F;
        look.target = Math::Vector3{8.0F * std::sin(r), 5.0F, 8.0F * std::cos(r)};
    }

    float RearHeadYaw(const std::size_t boneCount = 6U) const {
        Math::Quaternion rotation{};
        for (std::size_t i = 0; i < boneCount; ++i) {
            rotation = Math::Multiply(rotation, skeleton.pose[i].rotation);
        }
        const auto forward = Math::RotateVector(rotation, Math::Vector3{0, 0, 1});
        return std::atan2(forward.x, forward.z) / 0.017453292519943295F;
    }
};

} // namespace

TEST_F(AnimationGraphBoneNodesTest, TwoBoneIKPutsTheHandOnAReachableTarget) {
    AnimationGraphNode ik = Node(2U, Kind::TwoBoneIK, {3U});
    ik.bones = {"Shoulder", "Elbow", "Hand"};
    ik.target = Math::Vector3{1.0F, 1.0F, 0.0F};
    ik.pole = Math::Vector3{0.0F, 0.0F, 1.0F};
    ik.value = 1.0F;
    AnimationGraphComponent graph = Chain(ik);
    ASSERT_EQ(DescribeAnimationGraphProblem(graph), "");
    ASSERT_TRUE(Step(graph));
    const std::vector<Math::Vector3> at = GlobalPositions(skeleton);
    EXPECT_NEAR(at[2].x, 1.0F, 1e-3F);
    EXPECT_NEAR(at[2].y, 1.0F, 1e-3F);
    EXPECT_NEAR(at[2].z, 0.0F, 1e-3F);
    EXPECT_NEAR(Math::Length(at[1] - at[0]), 1.0F, 1e-3F) << "the bones keep their lengths";

    // From a Vector3 parameter, at half alpha: the hand only goes part of the way.
    graph.nodes[1].targetSource = AnimationGraphTargetSource::Parameter;
    graph.nodes[1].parameter = "Reach";
    AnimationParameter reach;
    reach.name = "Reach";
    reach.type = AnimationParameterType::Vector3;
    graph.parameters = {reach};
    graph.nodeStates.clear();
    ASSERT_TRUE(SetAnimationGraphVectorParameter(graph, "Reach", Math::Vector3{-1.0F, 1.0F, 0.0F}));
    EXPECT_FALSE(SetAnimationGraphVectorParameter(graph, "Missing", Math::Vector3{}));
    ASSERT_TRUE(Step(graph));
    EXPECT_NEAR(GlobalPositions(skeleton)[2].x, -1.0F, 1e-3F);
    graph.nodes[1].value = 0.0F;
    ASSERT_TRUE(Step(graph));
    EXPECT_NEAR(GlobalPositions(skeleton)[2].y, 2.0F, 1e-3F) << "no alpha: the pose as it was";
}

TEST_F(AnimationGraphBoneNodesTest, IKFadesOutWhileARagdollWritesThePoseAndComesBack) {
    AnimationGraphNode ik = Node(2U, Kind::TwoBoneIK, {3U});
    ik.bones = {"Shoulder", "Elbow", "Hand"};
    ik.target = Math::Vector3{1.0F, 1.0F, 0.0F};
    ik.pole = Math::Vector3{0.0F, 0.0F, 1.0F};
    ik.value = 1.0F;
    AnimationGraphComponent graph = Chain(ik);

    skeleton.ragdollWeight = 0.0F;
    ASSERT_TRUE(Step(graph));
    EXPECT_NEAR(GlobalPositions(skeleton)[2].x, 1.0F, 1e-3F) << "no ragdoll: the IK reaches";

    skeleton.ragdollWeight = 1.0F;
    graph.nodeStates.clear();
    ASSERT_TRUE(Step(graph));
    EXPECT_NEAR(GlobalPositions(skeleton)[2].x, 0.0F, 1e-3F) << "a ragdoll in charge: the pose as animated";
    EXPECT_NEAR(GlobalPositions(skeleton)[2].y, 2.0F, 1e-3F);

    skeleton.ragdollWeight = 0.0F;
    graph.nodeStates.clear();
    ASSERT_TRUE(Step(graph));
    EXPECT_NEAR(GlobalPositions(skeleton)[2].x, 1.0F, 1e-3F) << "the body stood up: the IK is back";
}

TEST_F(AnimationGraphBoneNodesTest, ModifyBoneAddsOrReplaces) {
    AnimationGraphNode modify = Node(2U, Kind::ModifyBone, {3U});
    modify.bones = {"Hand"};
    modify.target = Math::Vector3{0.5F, 0.0F, 0.0F};
    modify.value = 1.0F;
    AnimationGraphComponent graph = Chain(modify);
    ASSERT_TRUE(Step(graph));
    EXPECT_NEAR(skeleton.pose[2].position.x, 0.5F, 1e-5F);
    EXPECT_NEAR(skeleton.pose[2].position.y, 1.0F, 1e-5F) << "added to the pose";
    graph.nodes[1].modifyMode = AnimationBoneModifyMode::Replace;
    ASSERT_TRUE(Step(graph));
    EXPECT_NEAR(skeleton.pose[2].position.y, 0.0F, 1e-5F) << "instead of the pose";
    graph.nodes[1].value = 0.5F;
    ASSERT_TRUE(Step(graph));
    EXPECT_NEAR(skeleton.pose[2].position.y, 0.5F, 1e-5F) << "half way";
}

TEST_F(AnimationGraphBoneNodesTest, LookAtTurnsTheBoneToTheTargetWithinItsClamp) {
    AnimationGraphNode look = Node(2U, Kind::LookAt, {3U});
    look.bones = {"Shoulder"};
    look.pole = Math::Vector3{0.0F, 1.0F, 0.0F};   // the arm points along its Y
    look.target = Math::Vector3{5.0F, 0.0F, 0.0F};
    look.value = 1.0F;
    AnimationGraphComponent graph = Chain(look);
    ASSERT_TRUE(Step(graph));
    std::vector<Math::Vector3> at = GlobalPositions(skeleton);
    EXPECT_NEAR(at[2].x, 2.0F, 1e-3F) << "the whole arm now points at +X";
    EXPECT_NEAR(at[2].y, 0.0F, 1e-3F);
    graph.nodes[1].clampDegrees = 45.0F;
    ASSERT_TRUE(Step(graph));
    at = GlobalPositions(skeleton);
    EXPECT_NEAR(at[2].x, at[2].y, 1e-3F) << "stopped at 45 degrees";
}

TEST_F(AnimationGraphBoneNodesTest, BlendByBoolSwitchesWithItsFade) {
    Asset::AnimationClipAsset raised = clip;
    for (auto& track : raised.bones) {
        for (auto& sample : track.samples) {
            sample.pose.position.z = 3.0F;
        }
    }
    clipFor = [this, &raised](const Asset::AssetGuid guid) -> const Asset::AnimationClipAsset* {
        return guid.value == 7U ? &clip : guid.value == 8U ? &raised : nullptr;
    };
    AnimationGraphComponent graph;
    AnimationGraphNode byBool = Node(2U, Kind::BlendByBool, {3U, 4U});
    byBool.parameter = "Armed";
    byBool.fadeSeconds = 0.2F;
    byBool.fadeBackSeconds = 0.0F;
    AnimationGraphNode whenTrue = Node(3U, Kind::Clip, {});
    whenTrue.clip = Asset::AssetGuid{8U};
    AnimationGraphNode whenFalse = Node(4U, Kind::Clip, {});
    whenFalse.clip = Asset::AssetGuid{7U};
    graph.nodes = {Node(1U, Kind::Output, {2U}), byBool, whenTrue, whenFalse};
    AnimationParameter armed;
    armed.name = "Armed";
    armed.type = AnimationParameterType::Bool;
    graph.parameters = {armed};
    ASSERT_EQ(DescribeAnimationGraphProblem(graph), "");
    ASSERT_TRUE(Step(graph));
    EXPECT_NEAR(skeleton.pose[0].position.z, 0.0F, 1e-5F) << "false: the second input";
    ASSERT_TRUE(SetAnimationGraphParameter(graph, "Armed", 1.0F));
    ASSERT_TRUE(Step(graph));   // 0.1 s of a 0.2 s fade
    EXPECT_NEAR(skeleton.pose[0].position.z, 1.5F, 1e-4F) << "half way toward true";
    ASSERT_TRUE(Step(graph));
    EXPECT_NEAR(skeleton.pose[0].position.z, 3.0F, 1e-4F);
    ASSERT_TRUE(SetAnimationGraphParameter(graph, "Armed", 0.0F));
    ASSERT_TRUE(Step(graph));
    EXPECT_NEAR(skeleton.pose[0].position.z, 0.0F, 1e-4F) << "no fade back: at once";
}

TEST(AnimationGraphCharacterParametersTest, TheCharacterFeedsSpeedDirectionAndAir) {
    AnimationGraphComponent graph;
    const auto parameter = [](const char* name, const AnimationParameterSource source) {
        AnimationParameter p;
        p.name = name;
        p.source = source;
        return p;
    };
    graph.parameters = {parameter("Speed", AnimationParameterSource::CharacterSpeed),
                        parameter("Direction", AnimationParameterSource::CharacterDirection),
                        parameter("InAir", AnimationParameterSource::CharacterInAir),
                        parameter("Grounded", AnimationParameterSource::CharacterGrounded),
                        parameter("Mine", AnimationParameterSource::Script)};
    graph.parameters[4].value = 7.0F;
    const Math::Vector3 up{0.0F, 1.0F, 0.0F};
    EXPECT_EQ(WriteCharacterAnimationParameters(graph, Math::Vector3{0.0F, -9.0F, -3.0F}, up, Math::Quaternion{}, true), 4U);
    EXPECT_NEAR(graph.parameters[0].value, 3.0F, 1e-5F) << "ground speed: the fall does not count";
    EXPECT_NEAR(graph.parameters[1].value, 0.0F, 1e-4F) << "straight ahead (-Z)";
    EXPECT_EQ(graph.parameters[2].value, 0.0F);
    EXPECT_EQ(graph.parameters[3].value, 1.0F);
    EXPECT_EQ(graph.parameters[4].value, 7.0F) << "a script's parameter is left alone";
    static_cast<void>(WriteCharacterAnimationParameters(graph, Math::Vector3{2.0F, 0.0F, 0.0F}, up, Math::Quaternion{}, false));
    EXPECT_NEAR(graph.parameters[1].value, 90.0F, 1e-3F) << "to the right";
    EXPECT_EQ(graph.parameters[2].value, 1.0F);
    EXPECT_EQ(graph.parameters[3].value, 0.0F);
}

TEST_F(AnimationGraphBoneNodesTest, LookAtSharesYawButLeavesTheBodyPivotAndFeetAlone) {
    SkeletonBone root, hips, lower, middle, upper, head, foot;
    root.name = "Root";
    hips.name = "Rig:Hips";
    lower.name = "Lower";
    middle.name = "Middle";
    upper.name = "Upper";
    head.name = "Head";
    foot.name = "Foot";
    hips.parentIndex = 0;
    lower.parentIndex = 1;
    middle.parentIndex = 2;
    upper.parentIndex = 3;
    head.parentIndex = 4;
    foot.parentIndex = 1;
    for (auto* bone : {&lower, &middle, &upper, &head}) {
        bone->localPosition = Math::Vector3{0.0F, 1.0F, 0.0F};
    }
    foot.localPosition = Math::Vector3{0.0F, -1.0F, 0.4F};
    skeleton.bones = {root, hips, lower, middle, upper, head, foot};
    clip = RestClip(skeleton);

    AnimationGraphNode look = Node(2U, Kind::LookAt, {3U});
    look.bones = {"Head", "Upper", "Root", "Lower", "Rig:Hips", "Middle", "Upper"};
    look.value = 1.0F;
    look.clampDegrees = 180.0F; // Assisted mode still caps the head.
    constexpr float toRad = 0.017453292519943295F;
    const auto yaw = [](const auto& rotation) {
        const auto aim = Math::RotateVector(rotation, Math::Vector3{0.0F, 0.0F, 1.0F});
        return std::atan2(aim.x, aim.z) / toRad;
    };
    for (const float degrees : {-150.0F, -120.0F, -90.0F, 30.0F, 52.0F, 90.0F, 120.0F, 150.0F}) {
        const float turn = degrees * toRad;
        look.target = Math::Vector3{5.0F * std::sin(turn), 4.0F, 5.0F * std::cos(turn)};
        AnimationGraphComponent graph = Chain(look);
        ASSERT_TRUE(Step(graph));
        const float share = std::copysign(std::clamp((std::abs(degrees) - 45.0F) * 0.6F, 0.0F, 45.0F), degrees) / 6.0F;
        for (std::size_t i = 0; i < 3; ++i) {
            const float local = yaw(skeleton.pose[2 + i].rotation);
            if (degrees == 52.0F) {
                if (i == 0U) { EXPECT_NEAR(local, 0.0F, 0.001F); }
                if (i == 2U) { EXPECT_GT(local, 0.3F); }
            } else {
                EXPECT_NEAR(local, share * static_cast<float>(i + 1), 0.01F);
            }
        }
        EXPECT_NEAR(yaw(skeleton.pose[0].rotation), 0.0F, 0.001F);
        EXPECT_NEAR(yaw(skeleton.pose[1].rotation), 0.0F, 0.001F);
        const auto at = GlobalPositions(skeleton);
        EXPECT_NEAR(Math::Length(at[6] - foot.localPosition), 0.0F, 0.001F);
        auto global = skeleton.pose[0].rotation;
        for (std::size_t i = 1; i <= 5; ++i) {
            global = Math::Multiply(global, skeleton.pose[i].rotation);
        }
        EXPECT_NEAR(yaw(global), std::clamp(degrees, -120.0F, 120.0F), 0.01F);
    }
}

TEST_F(AnimationGraphBoneNodesTest, LookAtSpineDoesNotTurnItsOwnTarget) {
    SkeletonBone head;
    head.name = "Head";
    head.parentIndex = 2;
    head.localPosition = Math::Vector3{0.0F, 1.0F, 0.0F};
    SkeletonBone target;
    target.name = "AimTarget";
    target.parentIndex = 1;
    target.localPosition = Math::Vector3{5.0F, 2.0F, 0.0F};
    skeleton.bones.push_back(head);
    skeleton.bones.push_back(target);
    clip = RestClip(skeleton);

    AnimationGraphNode look = Node(2U, Kind::LookAt, {3U});
    look.bones = {"Head", "Shoulder", "Elbow", "Hand"};
    look.value = 1.0F;
    look.targetSource = AnimationGraphTargetSource::Bone;
    look.targetBone = target.name;
    auto graph = Chain(look);
    ASSERT_TRUE(Step(graph));
    const auto at = GlobalPositions(skeleton);
    EXPECT_NEAR(at[4].x, 5.0F, 1e-5F);
    EXPECT_NEAR(at[4].y, 3.0F, 1e-5F);
    EXPECT_NEAR(at[4].z, 0.0F, 1e-5F);
    for (std::size_t i = 0; i < 3; ++i) {
        EXPECT_NEAR(skeleton.pose[i].rotation.w, 1.0F, 1e-5F);
    }
}

TEST_F(AnimationGraphBoneNodesTest, SpineAssistRespondsBeforeCrossingAndReversesWithTheTarget) {
    for (const float sign : {-1.0F, 1.0F}) {
        auto graph = RearLookGraph();
        // Two assisting spine joints: the torso and head must both back off
        // rather than wasting the start of the drag at their angle clamps.
        graph.nodes[1].bones.pop_back();
        SetRearTarget(graph.nodes[1], 150.0F * sign);
        ASSERT_TRUE(Step(graph));
        ASSERT_NEAR(RearHeadYaw() * sign, 105.0F, 0.01F);
        float head = RearHeadYaw() * sign;
        float torso = RearHeadYaw(5U) * sign;
        for (int degrees = 151; degrees <= 160; ++degrees) {
            SetRearTarget(graph.nodes[1], static_cast<float>(degrees) * sign);
            for (int sample = 0; sample < 12; ++sample) {
                ASSERT_TRUE(Step(graph, 1.0F / 60.0F));
            }
            EXPECT_LT(RearHeadYaw() * sign, head - 0.01F) << degrees;
            EXPECT_LT(RearHeadYaw(5U) * sign, torso - 0.01F) << degrees;
            head = RearHeadYaw() * sign;
            torso = RearHeadYaw(5U) * sign;
        }
        for (int sample = 0; sample < 30; ++sample) {
            ASSERT_TRUE(Step(graph, 1.0F / 60.0F));
            EXPECT_NEAR(RearHeadYaw() * sign, head, 0.01F);
            EXPECT_NEAR(RearHeadYaw(5U) * sign, torso, 0.01F);
        }
        SetRearTarget(graph.nodes[1], 154.0F * sign);
        ASSERT_TRUE(Step(graph, 1.0F / 60.0F));
        EXPECT_GT(RearHeadYaw() * sign, head + 0.01F);
        EXPECT_GT(RearHeadYaw(5U) * sign, torso + 0.01F);
    }
}

TEST_F(AnimationGraphBoneNodesTest, SpineAssistStaysForwardForJitterDirectlyBehind) {
    auto graph = RearLookGraph();
    SetRearTarget(graph.nodes[1], 179.1F);
    ASSERT_TRUE(Step(graph));
    for (const float target : {179.1F, 179.8F, -179.8F, 179.9F, -179.1F, 180.0F}) {
        SetRearTarget(graph.nodes[1], target);
        ASSERT_TRUE(Step(graph, 1.0F / 60.0F));
        EXPECT_NEAR(RearHeadYaw(), 0.0F, 0.01F);
        EXPECT_NEAR(RearHeadYaw(5U), 0.0F, 0.01F);
    }
}

TEST_F(AnimationGraphBoneNodesTest, SpineAssistSwitchesSidesThroughFrontAtDifferentFrameRates) {
    for (const float fps : {30.0F, 60.0F, 120.0F}) {
        for (const float sign : {-1.0F, 1.0F}) {
            const float dt = 1.0F / fps;
            auto graph = RearLookGraph();
            SetRearTarget(graph.nodes[1], 150.0F * sign);
            ASSERT_TRUE(Step(graph, dt));
            ASSERT_NEAR(RearHeadYaw(), 120.0F * sign, 0.01F);
            SetRearTarget(graph.nodes[1], -150.0F * sign);
            ASSERT_TRUE(Step(graph, 0.0F));
            EXPECT_NEAR(RearHeadYaw(), 120.0F * sign, 0.01F);

            bool frontSeen = false;
            float last = RearHeadYaw() * sign;
            for (int sample = 0; sample < static_cast<int>(3.0F * fps); ++sample) {
                ASSERT_TRUE(Step(graph, dt));
                const float yaw = RearHeadYaw() * sign;
                EXPECT_LE(yaw, last + 0.03F);
                EXPECT_LE(last - yaw, 150.0F * dt + 0.03F);
                if (std::abs(yaw) <= 5.01F) { frontSeen = true; }
                if (yaw < -5.01F) { EXPECT_TRUE(frontSeen); }
                last = yaw;
            }
            EXPECT_TRUE(frontSeen);
            EXPECT_NEAR(last, -120.0F, 0.01F);
        }
    }
}

TEST_F(AnimationGraphBoneNodesTest, SpineAssistFollowsASlowSweepThroughFrontInBothDirections) {
    for (const float sign : {-1.0F, 1.0F}) {
        auto graph = RearLookGraph();
        SetRearTarget(graph.nodes[1], 150.0F * sign);
        ASSERT_TRUE(Step(graph));
        float last = 120.0F;
        for (int degrees = 150; degrees <= 210; ++degrees) {
            SetRearTarget(graph.nodes[1], static_cast<float>(degrees) * sign);
            for (int sample = 0; sample < 12; ++sample) {
                ASSERT_TRUE(Step(graph, 1.0F / 60.0F));
                const float yaw = RearHeadYaw() * sign;
                EXPECT_LE(yaw, last + 0.02F) << degrees;
                EXPECT_LE(last - yaw, 2.52F) << degrees;
                last = yaw;
            }
            if (degrees == 175) { EXPECT_GT(last, 0.1F); EXPECT_LT(last, 10.0F); }
            if (degrees == 180) { EXPECT_NEAR(last, 0.0F, 0.01F); }
            if (degrees == 185) { EXPECT_LT(last, -0.1F); EXPECT_GT(last, -10.0F); }
        }
        EXPECT_NEAR(last, -120.0F, 0.01F);
    }
}

TEST_F(AnimationGraphBoneNodesTest, SpineAssistShowsNormalTargetEditsInAHeldPreview) {
    auto graph = RearLookGraph();
    SetRearTarget(graph.nodes[1], 30.0F);
    ASSERT_TRUE(Step(graph));
    ASSERT_NEAR(RearHeadYaw(), 30.0F, 0.01F);
    SetRearTarget(graph.nodes[1], 36.0F);
    ASSERT_TRUE(Step(graph, 0.0F));
    EXPECT_NEAR(RearHeadYaw(), 36.0F, 0.01F);
    EXPECT_NEAR(graph.nodeStates[1].lookAtSteering.yaw, 30.0F * 0.017453292519943295F, 0.0001F);
}

TEST_F(AnimationGraphBoneNodesTest, SpineAssistDoesNotTeleportOnALateFrame) {
    auto graph = RearLookGraph();
    ASSERT_TRUE(Step(graph));
    const float before = RearHeadYaw();
    SetRearTarget(graph.nodes[1], -150.0F);
    ASSERT_TRUE(Step(graph, 0.8F));
    EXPECT_GE(RearHeadYaw(), before - 15.01F);
    EXPECT_LE(RearHeadYaw(), before);
}

} // namespace AE::Scene
