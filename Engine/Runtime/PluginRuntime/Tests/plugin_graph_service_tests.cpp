// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "animation_external_node.h"
#include "animation_graph_component.h"
#include "ae_plugin.hpp"
#include "native_plugin_host.h"
#include "plugin_services_runtime.h"

#include <algorithm>
#include <filesystem>
#include <string>
#include <vector>

#include <gtest/gtest.h>

namespace AE::PluginRuntime::Tests {
namespace {

const std::filesystem::path kGraphPluginPath{AE_TEST_PLUGIN_GRAPH_PATH};

struct ReportService final {
    AeServiceHeader header{sizeof(ReportService), 1U};
    void (*note)(const char* what) = nullptr;
};

std::vector<std::string>& Notes() {
    static std::vector<std::string> notes;
    return notes;
}

ReportService& Report() {
    static ReportService report{{sizeof(ReportService), 1U}, [](const char* what) { Notes().emplace_back(what); }};
    return report;
}

bool Noted(const std::string& line) {
    return std::ranges::find(Notes(), line) != Notes().end();
}

Scene::AnimationGraphNode FixtureNode() {
    Scene::AnimationGraphNode node;
    node.id = 1U;
    node.kind = Scene::AnimationGraphNodeKind::External;
    node.name = "Locomotion";
    node.externalType = "test.fixture_graph";
    Scene::AnimationExternalParameter scale;
    scale.name = "scale";
    scale.value = 2.0F;
    Scene::AnimationExternalParameter mode;
    mode.name = "mode";
    mode.kind = Scene::AnimationExternalValueKind::Text;
    mode.text = "fast";
    node.externalParameters = {scale, mode};
    return node;
}

TEST(PluginGraphService, APluginSuppliesAGraphNodeTypeTheEngineStepsAndRemovesOnUnload) {
    Notes().clear();
    Plugins::PluginServiceRegistry services;
    ASSERT_TRUE(services.Register("ae.report.v1", &Report()));
    ASSERT_TRUE(RegisterRuntimePluginServices(services));
    EXPECT_FALSE(RegisterRuntimePluginServices(services)) << "registered once";
    Plugins::NativePluginRegistry registry;
    Plugins::NativePluginHost host(registry, &services);
    const Plugins::NativePluginLoadResult loaded = host.Load(kGraphPluginPath);
    ASSERT_TRUE(loaded.IsLoaded()) << loaded.message;
    EXPECT_TRUE(Noted("second register: busy"));
    EXPECT_TRUE(Noted("incomplete: refused"));

    const auto type = Scene::AnimationExternalNodes().Find("test.fixture_graph");
    ASSERT_NE(type, nullptr);
    EXPECT_TRUE(type->OfferedInPalette()) << "older prefix had no flags";
    const auto legacy = Scene::AnimationExternalNodes().Find("test.legacy_graph");
    ASSERT_NE(legacy, nullptr);
    EXPECT_FALSE(legacy->OfferedInPalette());
    auto saved = FixtureNode();
    saved.externalType = "test.legacy_graph";
    EXPECT_EQ(legacy->Validate(saved), "");
    EXPECT_EQ(Scene::DescribeAnimationExternalNode(saved).size(), 2U);
    { const auto oldInstance = legacy->Create(saved); EXPECT_NE(oldInstance, nullptr); }
    EXPECT_EQ(Scene::AnimationExternalNodes().Find("test.incomplete"), nullptr);

    Scene::AnimationGraphNode node = FixtureNode();
    node.id = 17U;
    EXPECT_EQ(type->Validate(node), "");
    node.externalParameters[1].text = "bad";
    EXPECT_EQ(type->Validate(node), "mode bad is not allowed");
    node.externalParameters[1].text = "fast";

    // What the type describes for the editor, read from its text; the choices follow the node's own settings.
    std::vector<Scene::AnimationExternalField> fields = type->Fields(node);
    ASSERT_EQ(fields.size(), 2U);
    EXPECT_EQ(fields[0].name, "scale");
    EXPECT_EQ(fields[0].kind, Scene::AnimationExternalField::Kind::Number);
    EXPECT_EQ(fields[0].label, "Scale");
    EXPECT_FLOAT_EQ(fields[0].maximum, 10.0F);
    EXPECT_FLOAT_EQ(fields[0].step, 0.5F);
    EXPECT_FLOAT_EQ(fields[0].defaultNumber, 1.0F);
    EXPECT_EQ(fields[1].kind, Scene::AnimationExternalField::Kind::Choice);
    EXPECT_EQ(fields[1].defaultText, "slow");
    EXPECT_EQ(fields[1].choices, (std::vector<std::string>{"slow", "fast", "turbo"})) << "scale is 2 here";
    node.externalParameters[0].value = 1.0F;
    EXPECT_EQ(type->Fields(node)[1].choices, (std::vector<std::string>{"slow", "fast"}));
    node.externalParameters[0].value = 2.0F;
    EXPECT_EQ(Scene::DescribeAnimationExternalNode(node).size(), 2U);

    // A new node of the type holds every described setting at its default.
    Scene::AnimationGraphNode fresh;
    ASSERT_TRUE(Scene::InitializeAnimationExternalNode(fresh, "test.fixture_graph"));
    ASSERT_EQ(fresh.externalParameters.size(), 2U);
    EXPECT_EQ(fresh.externalParameters[0].kind, Scene::AnimationExternalValueKind::Float);
    EXPECT_FLOAT_EQ(fresh.externalParameters[0].value, 1.0F);
    EXPECT_EQ(fresh.externalParameters[1].text, "slow");
    EXPECT_FALSE(Scene::InitializeAnimationExternalNode(fresh, "test.nothing"));

    auto instance = type->Create(node);
    ASSERT_NE(instance, nullptr);
    EXPECT_TRUE(Noted("create Locomotion settings=2"));

    std::vector<Scene::AnimationParameter> parameters(2);
    parameters[0].name = "speed";
    parameters[0].value = 3.0F;
    parameters[1].name = "target";
    parameters[1].type = Scene::AnimationParameterType::Vector3;
    parameters[1].vector = Math::Vector3{10.0F, 0.0F, 0.0F};
    Scene::AnimationExternalContext context{node, parameters, 0.5F, Asset::AssetGuid{}, 0.0, false};
    const std::optional<Scene::AnimationExternalPlayback> playback = instance->Step(context);
    ASSERT_TRUE(playback.has_value());
    EXPECT_EQ(playback->clip.value, 7U);
    EXPECT_DOUBLE_EQ(playback->timeSeconds, 10.0 + 3.0 * 2.0 + 0.5);
    EXPECT_FLOAT_EQ(playback->speed, 1.5F);
    EXPECT_TRUE(playback->loop);
    EXPECT_FLOAT_EQ(playback->fadeSeconds, 0.25F);
    EXPECT_EQ(instance->Explain(), "steps 1");
    EXPECT_TRUE(Noted("preview owner: absent"));

    // Playing the clip it chose, it carries on.
    context.playingClip = Asset::AssetGuid{7U};
    context.playing = true;
    context.liveOwner = Scene::Entity{23U, 7U};
    EXPECT_FALSE(instance->Step(context).has_value());
    EXPECT_TRUE(Noted("live owner 23:7 node 17"));

    // A copy is independent.
    const auto copy = instance->Clone();
    ASSERT_NE(copy, nullptr);
    EXPECT_EQ(static_cast<Scene::IAnimationExternalNodeInstance&>(*copy).Explain(), "steps 2");
    static_cast<void>(instance->Step(context));
    EXPECT_EQ(instance->Explain(), "steps 3");
    EXPECT_EQ(static_cast<Scene::IAnimationExternalNodeInstance&>(*copy).Explain(), "steps 2");

    // Unloading: the plugin destroys the instances still alive, the type is gone, and the shells do nothing.
    Notes().clear();
    EXPECT_TRUE(host.Unload("ae.test-graph"));
    EXPECT_EQ(std::ranges::count(Notes(), "destroy"), 2) << "both live instances, destroyed by the plugin";
    EXPECT_EQ(Scene::AnimationExternalNodes().Find("test.fixture_graph"), nullptr);
    EXPECT_EQ(Scene::AnimationExternalNodes().Find("test.legacy_graph"), nullptr);
    EXPECT_TRUE(type->Fields(node).empty()) << "a type whose plugin is gone describes nothing";
    EXPECT_FALSE(instance->Step(context).has_value());
    EXPECT_EQ(instance->Explain(), "");
    Notes().clear();
    instance.reset();
    EXPECT_FALSE(Noted("destroy")) << "no call into the unloaded library";
    UnregisterRuntimePluginServices(services);
}

TEST(PluginGraphService, ShortStepsHaveNoLiveGraphOwner) {
    AeGraphStep step{};
    step.structSize = static_cast<std::uint32_t>(offsetof(AeGraphStep, graphNodeId));
    step.isLive = 1;
    step.ownerIndex = 23U;
    step.ownerGeneration = 7U;
    step.graphNodeId = 17U;
    EXPECT_FALSE(ae::GraphLiveOwner(step));
    step.structSize = sizeof(step);
    EXPECT_EQ(ae::GraphLiveOwner(step), (ae::LiveGraphOwner{23U, 7U, 17U}));
    step.isLive = 0;
    EXPECT_FALSE(ae::GraphLiveOwner(step));
}

} // namespace
} // namespace AE::PluginRuntime::Tests
