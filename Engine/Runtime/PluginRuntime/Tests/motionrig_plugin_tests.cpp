// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#include "ae_graph.h"
#include "animation_clip_asset.h"
#include "animation_external_node.h"
#include "animation_graph.h"
#include "native_plugin_host.h"
#include "plugin_service_registry.h"
#include "skeleton_3d.h"
#include "time_pose_contract.h"
#include <gtest/gtest.h>

namespace AE::PluginRuntime {
const AeGraphService *GraphServiceTable() noexcept;
}
namespace AE::PluginRuntime::Tests {
#ifdef AE_MOTIONRIG_LIBRARY_PATH
TEST(MotionRigPlugin, LoadsRealLibraryRegistersNodesSolvesAndUnloads) {
    Plugins::PluginServiceRegistry services;
    ASSERT_TRUE(services.Register(AE_SERVICE_GRAPH, GraphServiceTable(), AE_CAPABILITY_RUNTIME_GRAPH));
    Plugins::NativePluginRegistry registry;
    Plugins::NativePluginHost host(registry, &services);
    const auto loaded = host.Load(AE_MOTIONRIG_LIBRARY_PATH);
    ASSERT_TRUE(loaded.IsLoaded()) << loaded.message;
    for (const char *name : {"motionrig.hand_anchor", "motionrig.two_bone_arm_ik"}) {
        Scene::AnimationGraphNode node;
        ASSERT_TRUE(Scene::InitializeAnimationExternalNode(node, name));
        EXPECT_EQ(node.inputs.size(), 1U);
        EXPECT_TRUE(Scene::ValidateAnimationExternalNode(node).empty());
        const auto type = Scene::AnimationExternalNodes().Find(name);
        ASSERT_NE(type, nullptr);
        EXPECT_EQ(type->Fields(node).front().kind, Scene::AnimationExternalField::Kind::Bone);
        auto instance = type->Create(node);
        ASSERT_NE(instance, nullptr);
        std::vector<Scene::SkeletonBone> bones(4);
        bones[0].name = "upperarm_l";
        bones[1].name = "lowerarm_l";
        bones[2].name = "hand_l";
        bones[3].name = "head";
        bones[1].parentIndex = 0;
        bones[2].parentIndex = 1;
        std::vector<Core::TransformPose> pose(4);
        pose[1].position.x = 1;
        pose[2].position.x = 1;
        const std::vector<Scene::AnimationParameter> parameters;
        Scene::AnimationExternalContext context{node, parameters};
        instance->ModifyPose(context, bones, pose);
        EXPECT_EQ(instance->Explain(), "Arm solved.");
        EXPECT_NE(pose[0].rotation.w, 1.0F);
        EXPECT_EQ(pose[1].position.x, 1.0F);
        EXPECT_NE(instance->Clone(), nullptr);
    }
    EXPECT_TRUE(host.Unload("ae.motionrig"));
    EXPECT_EQ(Scene::AnimationExternalNodes().Find("motionrig.hand_anchor"), nullptr);
    EXPECT_EQ(Scene::AnimationExternalNodes().Find("motionrig.two_bone_arm_ik"), nullptr);
}

class MotionRigGraphTest : public ::testing::Test {
  protected:
    Plugins::PluginServiceRegistry services;
    Plugins::NativePluginRegistry registry;
    Plugins::NativePluginHost host{registry, &services};
    Scene::AnimationGraphComponent graph;
    Scene::Skeleton3DComponent skeleton;
    Asset::AnimationClipAsset clip;
    void SetUp() override {
        ASSERT_TRUE(services.Register(AE_SERVICE_GRAPH, GraphServiceTable(), AE_CAPABILITY_RUNTIME_GRAPH));
        ASSERT_TRUE(host.Load(AE_MOTIONRIG_LIBRARY_PATH).IsLoaded());
        graph.nodes.resize(3);
        auto &output = graph.nodes[0];
        output.id = 1;
        output.kind = Scene::AnimationGraphNodeKind::Output;
        output.inputs = {3};
        auto &source = graph.nodes[1];
        source.id = 2;
        source.kind = Scene::AnimationGraphNodeKind::Clip;
        source.clip = Asset::AssetGuid{42};
        auto &modifier = graph.nodes[2];
        modifier.id = 3;
        ASSERT_TRUE(Scene::InitializeAnimationExternalNode(modifier, "motionrig.hand_anchor"));
        modifier.inputs = {2};
        skeleton.bones.resize(4);
        const char *names[]{"upperarm_l", "lowerarm_l", "hand_l", "head"};
        clip.durationSeconds = 10;
        for (int i = 0; i < 4; ++i) {
            auto &bone = skeleton.bones[i];
            bone.name = names[i];
            if (i == 1 || i == 2) {
                bone.parentIndex = i - 1;
                bone.localPosition.x = 1;
            }
            Asset::AnimationAssetSample first;
            first.pose.position = bone.localPosition;
            auto last = first;
            last.timeSeconds = 10;
            clip.bones.push_back(Asset::AnimationAssetBoneTrack{bone.name, {first, last}});
        }
        ASSERT_TRUE(Scene::IsAnimationGraphComponentValid(graph));
    }
    void TearDown() override { static_cast<void>(host.Unload("ae.motionrig")); }
    void Set(const char *name, float number, const std::string &text = {}) {
        for (const auto &field : Scene::DescribeAnimationExternalNode(graph.nodes[2]))
            if (field.name == name) {
                ASSERT_TRUE(Scene::SetAnimationExternalSetting(graph.nodes[2], field, number, text));
                return;
            }
        FAIL() << "Missing field " << name;
    }
    void Step() {
        ASSERT_TRUE(Scene::StepSkeletalAnimationGraph(
            graph, [this](Asset::AssetGuid id) { return id.value == 42 ? &clip : nullptr; }, 1.0F / 60.0F, skeleton));
    }
    void ExpectInput() {
        ASSERT_EQ(skeleton.pose.size(), 4U);
        EXPECT_NEAR(skeleton.pose[0].rotation.w, 1, 1e-6);
    }
    void ExpectSolved() {
        ASSERT_EQ(skeleton.pose.size(), 4U);
        EXPECT_LT(std::abs(skeleton.pose[0].rotation.w), 0.99F);
    }
};

TEST_F(MotionRigGraphTest, EyeFocusTracksTheClipAndPassesThroughMissingEyes) {
    ASSERT_TRUE(Scene::InitializeAnimationExternalNode(graph.nodes[2], "motionrig.eye_focus"));
    graph.nodes[2].inputs = {2};
    skeleton.bones.clear();
    skeleton.bones.resize(5);
    clip.bones.clear();
    const char *names[]{"head", "eye_l", "eye_r", "LookAt_Target", "eyelid"};
    for (int i = 0; i < 5; ++i) {
        auto &bone = skeleton.bones[i];
        bone.name = names[i];
        bone.parentIndex = i == 0 || i == 3 ? -1 : 0;
        if (i == 1) bone.localPosition.x = -0.032F;
        if (i == 2) bone.localPosition.x = 0.032F;
        if (i == 3) {
            bone.localPosition.x = 0.4F;
            bone.localPosition.z = 2.0F;
        }
        Asset::AnimationAssetSample first;
        first.pose.position = bone.localPosition;
        auto last = first;
        last.timeSeconds = 10;
        clip.bones.push_back(Asset::AnimationAssetBoneTrack{bone.name, {first, last}});
    }
    ASSERT_TRUE(Scene::ValidateAnimationExternalNode(graph.nodes[2]).empty());
    Step();
    ASSERT_EQ(skeleton.pose.size(), 5U);
    EXPECT_GT(skeleton.pose[1].rotation.y, 0.08F);
    EXPECT_GT(skeleton.pose[2].rotation.y, 0.08F);
    EXPECT_FLOAT_EQ(skeleton.pose[0].rotation.w, 1.0F);
    EXPECT_FLOAT_EQ(skeleton.pose[4].rotation.w, 1.0F);

    Set("eye_r", 0, "not_present");
    Step();
    ASSERT_EQ(skeleton.pose.size(), 5U);
    for (const auto &bone : skeleton.pose)
        EXPECT_FLOAT_EQ(bone.rotation.w, 1.0F);
    EXPECT_TRUE(host.Unload("ae.motionrig"));
    EXPECT_EQ(Scene::AnimationExternalNodes().Find("motionrig.eye_focus"), nullptr);
}

TEST_F(MotionRigGraphTest, AnimatedCharacterKeepsHandAtHeadOffsetAcrossPlayback) {
    // A parented character rig with a moving torso, head, and animated shoulder.
    const char *names[]{"root", "chest", "upperarm_l", "lowerarm_l", "hand_l", "neck", "head"};
    const int parents[]{-1, 0, 1, 2, 3, 1, 5};
    skeleton.bones.clear();
    clip.bones.clear();
    skeleton.bones.resize(7);
    clip.durationSeconds = 2.0;
    graph.nodes[1].loop = false;
    for (int i = 0; i < 7; ++i) {
        auto &bone = skeleton.bones[i];
        bone.name = names[i];
        bone.parentIndex = parents[i];
        if (i == 3 || i == 4)
            bone.localPosition.x = 1;
        if (i == 5)
            bone.localPosition.y = 0.3F;
        Asset::AnimationAssetSample first;
        first.pose.position = bone.localPosition;
        auto last = first;
        last.timeSeconds = 2.0;
        if (i == 1) { // turn and raise the torso over two seconds
            last.pose.rotation.z = 0.17364818F;
            last.pose.rotation.w = 0.98480775F;
            last.pose.position.y = 0.12F;
        }
        if (i == 2) { // an independent shoulder animation is blended by the solver
            last.pose.rotation.z = -0.25881905F;
            last.pose.rotation.w = 0.96592583F;
        }
        if (i == 6) { // head pitches up as the character moves
            last.pose.rotation.x = 0.5F;
            last.pose.rotation.w = 0.8660254F;
        }
        clip.bones.push_back(Asset::AnimationAssetBoneTrack{bone.name, {first, last}});
    }
    Set("target_x", 1.0F);
    Set("target_y", 0.35F);
    Set("target_z", 0.1F);
    Set("pole_x", 0.0F);
    Set("pole_y", 1.0F);
    Set("pole_anchor", 1.0F);
    Set("orient_hand", 1.0F);
    ASSERT_TRUE(Scene::IsAnimationGraphComponentValid(graph));
    Math::Vector3 previousElbow{};
    for (int frame = 0; frame < 120; ++frame) {
        Step();
        ASSERT_EQ(skeleton.pose.size(), 7U);
        std::array<Math::Vector3, 7> positions{};
        std::array<Math::Quaternion, 7> rotations{};
        for (int i = 0; i < 7; ++i) {
            const auto &local = skeleton.pose[i];
            const int parent = parents[i];
            if (parent < 0) {
                positions[i] = local.position;
                rotations[i] = local.rotation;
            } else {
                positions[i] = positions[parent] + Math::RotateVector(rotations[parent], local.position);
                rotations[i] = Math::Multiply(rotations[parent], local.rotation);
            }
        }
        const Math::Vector3 expected =
            positions[6] + Math::RotateVector(rotations[6], Math::Vector3{1.0F, 0.35F, 0.1F});
        EXPECT_LT(Math::Length(positions[4] - expected), 0.002F) << "frame " << frame;
        EXPECT_LT(Math::Length(positions[3] - previousElbow), frame == 0 ? 3.0F : 0.08F)
            << "elbow jump at frame " << frame;
        previousElbow = positions[3];
    }
    EXPECT_GT(graph.nodeStates[1].timeSeconds, 1.9);
}

TEST_F(MotionRigGraphTest, LiveSettingsRefreshOnlyTheModifier) {
    Step();
    ExpectSolved();
    const double before = graph.nodeStates[1].timeSeconds;
    Set("weight", 0);
    Step();
    ExpectInput();
    EXPECT_GT(graph.nodeStates[1].timeSeconds, before);
    Set("weight", 1);
    Step();
    ExpectSolved();
}
TEST_F(MotionRigGraphTest, UnloadAndReloadRestoresExistingGraph) {
    Step();
    ExpectSolved();
    ASSERT_TRUE(host.Unload("ae.motionrig"));
    Step();
    ExpectInput();
    ASSERT_TRUE(host.Load(AE_MOTIONRIG_LIBRARY_PATH).IsLoaded());
    Step();
    ExpectSolved();
}
TEST_F(MotionRigGraphTest, InvalidBoneCanBeRepairedDuringPlayback) {
    Step();
    ExpectSolved();
    Set("lower", 0, "missing");
    Step();
    ExpectInput();
    Set("lower", 0, "lowerarm_l");
    Step();
    ExpectSolved();
}
TEST_F(MotionRigGraphTest, ParameterAndRagdollWeightsPassThroughInput) {
    Set("weight_parameter", 0, "ArmBlend");
    Scene::AnimationParameter blend;
    blend.name = "ArmBlend";
    blend.value = 0;
    graph.parameters.push_back(blend);
    Step();
    ExpectInput();
    ASSERT_TRUE(Scene::SetAnimationGraphParameter(graph, "ArmBlend", 1));
    Step();
    ExpectSolved();
    skeleton.ragdollWeight = 1;
    Step();
    ExpectInput();
    skeleton.ragdollWeight = 0;
    Step();
    ExpectSolved();
}

TEST_F(MotionRigGraphTest, ClonedGraphKeepsIndependentLiveSettings) {
    Step();
    ExpectSolved();
    auto copy = graph;
    Set("weight", 0);
    Step();
    ExpectInput();
    ASSERT_TRUE(
        Scene::StepSkeletalAnimationGraph(copy, [this](Asset::AssetGuid) { return &clip; }, 1.0F / 60.0F, skeleton));
    ExpectSolved();
    EXPECT_NE(graph.nodeStates[2].external.Get(), copy.nodeStates[2].external.Get());
}
TEST_F(MotionRigGraphTest, UnrelatedRegistryChangeKeepsTheLiveInstance) {
    Step();
    ExpectSolved();
    const auto *instance = graph.nodeStates[2].external.Get();
    ASSERT_TRUE(Scene::AnimationExternalNodes().Unregister("motionrig.two_bone_arm_ik"));
    Step();
    ExpectSolved();
    EXPECT_EQ(graph.nodeStates[2].external.Get(), instance);
}
TEST_F(MotionRigGraphTest, InvalidSettingsCanBeRepairedWithoutResettingTheClip) {
    Step();
    ExpectSolved();
    const double before = graph.nodeStates[1].timeSeconds;
    Set("min_bend", 170);
    Step();
    ExpectInput();
    EXPECT_GT(graph.nodeStates[1].timeSeconds, before);
    Set("min_bend", 1);
    Step();
    ExpectSolved();
}

#endif
} // namespace AE::PluginRuntime::Tests
