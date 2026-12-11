// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#include "ae_graph.h"
#include "animation_external_node.h"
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
#endif
} // namespace AE::PluginRuntime::Tests
