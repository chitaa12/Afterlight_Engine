// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#include <algorithm>
#include <cmath>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "animation_clip_asset.h"
#include "animation_external_node.h"
#include "animation_graph.h"
#include "animation_graph_component.h"
#include "skeleton_3d.h"
#include "character_animation_motion.h"
#include "quaternion.h"

namespace AE::Scene {
namespace {

using Kind = AnimationGraphNodeKind;

/// A two-bone arm: Shoulder at the origin, Hand 1 above it.
[[nodiscard]] Skeleton3DComponent Arm() {
    Skeleton3DComponent skeleton;
    SkeletonBone shoulder;
    shoulder.name = "Shoulder";
    SkeletonBone hand;
    hand.name = "Hand";
    hand.parentIndex = 0;
    hand.localPosition = Math::Vector3{0.0F, 1.0F, 0.0F};
    skeleton.bones = {shoulder, hand};
    return skeleton;
}

/// A one-second clip holding the hand `height` above the shoulder, with an event at 0.5 s.
[[nodiscard]] Asset::AnimationClipAsset HandAt(const float height) {
    Asset::AnimationClipAsset clip;
    clip.durationSeconds = 1.0;
    for (const char* name : {"Shoulder", "Hand"}) {
        Asset::AnimationAssetSample a;
        a.pose.position = std::string(name) == "Hand" ? Math::Vector3{0.0F, height, 0.0F} : Math::Vector3{};
        Asset::AnimationAssetSample b = a;
        b.timeSeconds = 1.0;
        clip.bones.push_back(Asset::AnimationAssetBoneTrack{name, {a, b}});
    }
    return clip;
}

using Script = std::function<std::optional<AnimationExternalPlayback>(int step, const AnimationExternalContext&)>;

/// A node type whose decisions a test writes as a lambda.
class ScriptedType final : public IAnimationExternalNodeType {
public:
    explicit ScriptedType(Script script, std::string problem = {}) : m_script(std::move(script)), m_problem(std::move(problem)) {}
    [[nodiscard]] std::string_view TypeName() const noexcept override {
        return "test.scripted";
    }
    [[nodiscard]] std::string Validate(const AnimationGraphNode&) const override {
        return m_problem;
    }
    [[nodiscard]] std::unique_ptr<IAnimationExternalNodeInstance> Create(const AnimationGraphNode&) const override {
        return std::make_unique<Instance>(m_script);
    }

private:
    class Instance final : public IAnimationExternalNodeInstance {
    public:
        explicit Instance(Script script) : m_script(std::move(script)) {}
        [[nodiscard]] std::unique_ptr<IAnimationExternalInstance> Clone() const override {
            return std::make_unique<Instance>(*this);
        }
        [[nodiscard]] std::optional<AnimationExternalPlayback> Step(const AnimationExternalContext& context) override {
            return m_script(m_step++, context);
        }
        [[nodiscard]] std::string Explain() const override {
            return "step " + std::to_string(m_step);
        }

    private:
        Script m_script;
        int m_step = 0;
    };
    Script m_script;
    std::string m_problem;
};

[[nodiscard]] AnimationGraphNode Node(const std::uint32_t id, const Kind kind, std::vector<std::uint32_t> inputs) {
    AnimationGraphNode node;
    node.id = id;
    node.kind = kind;
    node.name = "Node" + std::to_string(id);
    node.inputs = std::move(inputs);
    return node;
}

class AnimationExternalNodeTest : public ::testing::Test {
protected:
    void SetUp() override {
        ASSERT_EQ(AnimationExternalNodes().Count(), 0U) << "another test left a type registered";
        graph.nodes = {Node(1U, Kind::Output, {2U}), Node(2U, Kind::External, {})};
        graph.nodes[1].externalType = "test.scripted";
    }
    void TearDown() override {
        AnimationExternalNodes().Unregister("test.scripted");
    }
    void Register(Script script, std::string problem = {}) {
        ASSERT_TRUE(AnimationExternalNodes().Register(std::make_shared<ScriptedType>(std::move(script), std::move(problem))));
    }
    bool Step(const float seconds = 0.1F, const Entity liveOwner = kInvalidEntity) {
        return StepSkeletalAnimationGraph(graph, clipFor, seconds, skeleton, AnimationDriverComponent{}, liveOwner);
    }
    float HandHeight() const {
        return skeleton.pose[1].position.y;
    }

    Skeleton3DComponent skeleton = Arm();
    Asset::AnimationClipAsset low = HandAt(1.0F);
    Asset::AnimationClipAsset high = HandAt(3.0F);
    AnimationGraphComponent graph;
    AnimationClipResolver clipFor = [this](const Asset::AssetGuid guid) -> const Asset::AnimationClipAsset* {
        return guid.value == 7U ? &low : (guid.value == 8U ? &high : nullptr);
    };
};


TEST_F(AnimationExternalNodeTest, RetriesCreationWhenPluginResourcesBecomeAvailable) {
    class DeferredType final : public IAnimationExternalNodeType {
    public:
        explicit DeferredType(std::shared_ptr<bool> available) : ready(std::move(available)), source(
            [](int, const AnimationExternalContext&) -> std::optional<AnimationExternalPlayback> {
                AnimationExternalPlayback playback; playback.clip = Asset::AssetGuid{8U}; return playback;
            }) {}
        std::string_view TypeName() const noexcept override { return source.TypeName(); }
        std::string Validate(const AnimationGraphNode&) const override { return *ready ? "" : "Resources still loading"; }
        std::unique_ptr<IAnimationExternalNodeInstance> Create(const AnimationGraphNode& node) const override {
            return *ready ? source.Create(node) : nullptr;
        }
    private:
        std::shared_ptr<bool> ready;
        ScriptedType source;
    };
    auto ready = std::make_shared<bool>(false);
    ASSERT_TRUE(AnimationExternalNodes().Register(std::make_shared<DeferredType>(ready)));
    EXPECT_FALSE(Step());
    *ready = true;
    ASSERT_TRUE(Step());
    EXPECT_FLOAT_EQ(HandHeight(), 3.0F);
}

TEST_F(AnimationExternalNodeTest, ATypeChoosesTheClipAndTheEngineSamplesIt) {
    Register([](const int step, const AnimationExternalContext& context) -> std::optional<AnimationExternalPlayback> {
        if (step == 0) {
            EXPECT_FALSE(context.playing);
            AnimationExternalPlayback playback;
            playback.clip = Asset::AssetGuid{8U};
            playback.timeSeconds = 0.25;
            return playback;
        }
        EXPECT_TRUE(context.playing);
        EXPECT_EQ(context.playingClip.value, 8U);
        return std::nullopt;
    });
    ASSERT_EQ(DescribeAnimationGraphProblem(graph), "");
    ASSERT_TRUE(Step());
    EXPECT_FLOAT_EQ(HandHeight(), 3.0F);
    ASSERT_TRUE(Step());
    EXPECT_FLOAT_EQ(HandHeight(), 3.0F) << "no answer keeps the animation going";
    // The node played on by the engine: 0.25 + 0.1 + 0.1.
    EXPECT_NEAR(graph.nodeStates[1].externalTimeSeconds, 0.45, 1e-5);
    EXPECT_EQ(ExplainAnimationExternalNode(graph, 2U), "step 2");
}

TEST_F(AnimationExternalNodeTest, LiveOwnerKeepsItsGenerationAndDoesNotLeakIntoPreview) {
    std::vector<Entity> owners;
    Register([&](const int step, const AnimationExternalContext& context) -> std::optional<AnimationExternalPlayback> {
        EXPECT_EQ(context.node.id, 2U);
        owners.push_back(context.liveOwner);
        if (step == 0) {
            return AnimationExternalPlayback{Asset::AssetGuid{8U}};
        }
        return std::nullopt;
    });
    ASSERT_TRUE(Step());
    ASSERT_TRUE(Step(0.1F, Entity{23U, 7U}));
    ASSERT_TRUE(Step(0.1F, Entity{23U, 8U}));
    ASSERT_TRUE(Step());
    EXPECT_EQ(owners, (std::vector<Entity>{kInvalidEntity, Entity{23U, 7U}, Entity{23U, 8U}, kInvalidEntity}));
    EXPECT_FLOAT_EQ(HandHeight(), 3.0F);
}

TEST_F(AnimationExternalNodeTest, ASwitchFadesFromWhatWasPlaying) {
    Register([](const int step, const AnimationExternalContext&) -> std::optional<AnimationExternalPlayback> {
        AnimationExternalPlayback playback;
        if (step == 0) {
            playback.clip = Asset::AssetGuid{7U};
            return playback;
        }
        if (step == 1) {
            playback.clip = Asset::AssetGuid{8U};
            playback.fadeSeconds = 0.4F;
            return playback;
        }
        return std::nullopt;
    });
    ASSERT_TRUE(Step(0.1F));
    EXPECT_FLOAT_EQ(HandHeight(), 1.0F);
    ASSERT_TRUE(Step(0.1F));   // the switch: a quarter of the 0.4 s fade has passed
    EXPECT_NEAR(HandHeight(), 1.0F + 2.0F * 0.25F, 1e-4F);
    ASSERT_TRUE(Step(0.2F));
    EXPECT_NEAR(HandHeight(), 1.0F + 2.0F * 0.75F, 1e-4F);
    ASSERT_TRUE(Step(0.2F));
    EXPECT_NEAR(HandHeight(), 3.0F, 1e-4F);
    EXPECT_EQ(graph.nodeStates[1].externalFromClip.value, 0U) << "the fade is over";
}


TEST_F(AnimationExternalNodeTest, RateOnlyHoldsThenAdvancesWithoutSeekingOrRestartingFadeAndEvents) {
    high.events = {{0.1, "first"}, {0.35, "first_plant"}};
    Register([](const int step, const AnimationExternalContext&) -> std::optional<AnimationExternalPlayback> {
        if (step == 0) return AnimationExternalPlayback{Asset::AssetGuid{7U}};
        if (step == 1) return AnimationExternalPlayback{Asset::AssetGuid{8U}, 0.0, 1.0F, false, 0.2F};
        if (step == 2) return AnimationExternalPlayback{Asset::AssetGuid{8U}, 0.9, 0.0F, true, 1.0F, true};
        if (step == 3) return AnimationExternalPlayback{Asset::AssetGuid{99U}, 0.9, 10.0F, true, 1.0F, true};
        if (step == 4) return AnimationExternalPlayback{Asset::AssetGuid{8U}, 0.0, 3.0F, true, 1.0F, true};
        if (step == 5) return AnimationExternalPlayback{Asset::AssetGuid{8U}, 0.0, -1.0F, true, 1.0F, true};
        return std::nullopt;
    });
    ASSERT_TRUE(Step());
    ASSERT_TRUE(Step());
    EXPECT_NEAR(HandHeight(), 2.0F, 1e-5F);
    EXPECT_EQ(graph.firedEvents, (std::vector<std::string>{"first"}));
    ASSERT_TRUE(Step());
    EXPECT_NEAR(HandHeight(), 3.0F, 1e-5F);
    EXPECT_NEAR(graph.nodeStates[1].externalTimeSeconds, 0.1, 1e-5);
    EXPECT_TRUE(graph.firedEvents.empty());
    EXPECT_FALSE(graph.nodeStates[1].externalLoop);
    ASSERT_TRUE(Step());
    EXPECT_EQ(graph.nodeStates[1].externalClip.value, 8U);
    EXPECT_NEAR(graph.nodeStates[1].externalTimeSeconds, 0.1, 1e-5);
    ASSERT_TRUE(Step());
    EXPECT_NEAR(graph.nodeStates[1].externalTimeSeconds, 0.4, 1e-5);
    EXPECT_EQ(graph.firedEvents, (std::vector<std::string>{"first_plant"}));
    ASSERT_TRUE(Step());
    EXPECT_NEAR(graph.nodeStates[1].externalTimeSeconds, 0.7, 1e-5);
    EXPECT_TRUE(graph.firedEvents.empty());
}


// A planted marker moves backwards in the in-place clip in proportion to
// authored travel. Play it on two measured paths and compare world drift.
TEST_F(AnimationExternalNodeTest, RateControlledStartMatchesAPlantedPointAtTwoMovementSpeeds) {
    const double authoredSpeed = 1.6;
    high.bones[1].samples.back().pose.position.z = -static_cast<float>(authoredSpeed);
    for (const float travelSpeed : {0.8F, 2.4F}) {
        for (const bool match : {false, true}) {
            ResetAnimationGraph(graph);
            AnimationExternalNodes().Unregister("test.scripted");
            Register([=](const int step, const AnimationExternalContext&) -> std::optional<AnimationExternalPlayback> {
                if (step == 0) return AnimationExternalPlayback{Asset::AssetGuid{8U}, 0.0, 0.0F, false, 0.0F};
                if (step == 1 || match) {
                    const float speed = match ? static_cast<float>(travelSpeed / authoredSpeed) : 1.0F;
                    return AnimationExternalPlayback{Asset::AssetGuid{8U}, 0.0, speed, false, 0.0F, true};
                }
                return std::nullopt;
            });
            constexpr float dt = 1.0F / 60.0F;
            ASSERT_TRUE(Step(dt));
            float worst = 0.0F;
            for (int i = 1; i <= 20; ++i) {
                ASSERT_TRUE(Step(dt));
                const float actorDistance = static_cast<float>(i) * dt * travelSpeed;
                const float footWorld = actorDistance + skeleton.pose[1].position.z;
                worst = std::max(worst, std::abs(footWorld));
            }
            if (match) EXPECT_LT(worst, 0.0001F);
            else EXPECT_GT(worst, 0.2F);
        }
    }
}



TEST_F(AnimationExternalNodeTest, InterruptingAClipFadeKeepsTheDisplayedPose) {
    high.events = {{0.15, "discarded_push"}};
    Register([](int step, const AnimationExternalContext&) -> std::optional<AnimationExternalPlayback> {
        if (step == 0) return AnimationExternalPlayback{Asset::AssetGuid{7U}};
        if (step == 1 || step == 3) return AnimationExternalPlayback{Asset::AssetGuid{8U}, 0, 1.F, false, .4F};
        if (step == 2) return AnimationExternalPlayback{Asset::AssetGuid{7U}, 0, 1.F, false, .4F};
        return std::nullopt;
    });
    ASSERT_TRUE(Step(.1F));
    ASSERT_TRUE(Step(.1F));
    EXPECT_NEAR(HandHeight(),1.5F,1e-5F);
    ASSERT_TRUE(Step(0.F)); // interrupt the fade without giving the new one time to move
    EXPECT_NEAR(HandHeight(),1.5F,1e-5F);
    EXPECT_TRUE(graph.firedEvents.empty());
    ASSERT_TRUE(Step(0.F)); // a second interruption is continuous too
    EXPECT_NEAR(HandHeight(),1.5F,1e-5F);
    ASSERT_TRUE(Step(.4F));
    EXPECT_NEAR(HandHeight(),3.F,1e-5F);
}

TEST_F(AnimationExternalNodeTest, ExplicitSettleDoesNotAdvanceTheDiscardedPose) {
    low.bones[1].samples.back().pose.position.y = 5.F;
    low.events = {{.25, "discarded_push"}};
    Register([](int step, const AnimationExternalContext&) -> std::optional<AnimationExternalPlayback> {
        if (step == 0) return AnimationExternalPlayback{Asset::AssetGuid{7U}};
        if (step == 2) {
            AnimationExternalPlayback stop{Asset::AssetGuid{8U}, 0, 0.F, false, .4F};
            stop.poseSettle = true;
            return stop;
        }
        return std::nullopt;
    });
    ASSERT_TRUE(Step(.1F));
    ASSERT_TRUE(Step(.1F));
    const float shown = HandHeight();
    ASSERT_TRUE(Step(0.F));
    EXPECT_NEAR(HandHeight(),shown,1e-5F);
    ASSERT_TRUE(Step(.1F));
    EXPECT_GT(HandHeight(),shown);
    EXPECT_LT(HandHeight(),3.F);
    EXPECT_TRUE(graph.firedEvents.empty());
    ASSERT_TRUE(Step(.4F));
    EXPECT_NEAR(HandHeight(),3.F,1e-5F);
}

TEST_F(AnimationExternalNodeTest, PlantedSettleCarriesOnlyTheOutgoingSupportUntilItsFade) {
    struct ContactProbe final : IAnimationExternalNodeType {
        struct Instance final : IAnimationExternalNodeInstance {
            explicit Instance(AnimationFootWeights& weights) : seen(weights) {}
            AnimationFootWeights& seen;
            std::unique_ptr<IAnimationExternalInstance> Clone() const override {
                return std::make_unique<Instance>(seen);
            }
            bool IsPoseModifier() const noexcept override { return true; }
            std::optional<AnimationExternalPlayback> Step(const AnimationExternalContext&) override { return std::nullopt; }
            void ModifyPose(const AnimationExternalContext& c, std::span<const SkeletonBone>,
                            std::span<Core::TransformPose>) override { seen = c.contacts; }
        };
        explicit ContactProbe(AnimationFootWeights& weights) : seen(weights) {}
        AnimationFootWeights& seen;
        std::string_view TypeName() const noexcept override { return "test.contacts"; }
        std::string Validate(const AnimationGraphNode&) const override { return {}; }
        bool WantsFootContact() const noexcept override { return true; }
        bool IsPoseModifier() const noexcept override { return true; }
        std::unique_ptr<IAnimationExternalNodeInstance> Create(const AnimationGraphNode&) const override {
            return std::make_unique<Instance>(seen);
        }
    };
    struct ProbeScope final {
        ~ProbeScope() { AnimationExternalNodes().Unregister("test.contacts"); }
    } cleanup;
    AnimationFootWeights weights;
    ASSERT_TRUE(AnimationExternalNodes().Register(std::make_shared<ContactProbe>(weights)));
    graph.nodes[0].inputs = {3U};
    graph.nodes.push_back(Node(3U,Kind::External,{2U}));
    graph.nodes.back().externalType = "test.contacts";
    low.events = {{.02,"FootPlant_L"},{.13,"FootRelease_L"},{.14,"FootPlant_R"},{.90,"FootRelease_R"}};
    // The incoming stop has no contact track. Known outgoing swing must
    // still be zero while settling so the terminal solver can keep its lock.
    Register([](int step, const AnimationExternalContext&) -> std::optional<AnimationExternalPlayback> {
        if (step == 0) return AnimationExternalPlayback{Asset::AssetGuid{7U},.04,1.F,false};
        if (step == 1) {
            AnimationExternalPlayback stop{Asset::AssetGuid{8U},0,1.F,false,.4F};
            stop.poseSettle = stop.plantedSettle = true;
            return stop;
        }
        return std::nullopt;
    });
    const Entity player{1U,1U};
    const AnimationGroundFrame floor{};
    AnimationDriverComponent mixer;
    mixer.processCallback = AnimationProcessCallback::Physics;
    const auto step = [&](float dt) {
        return StepGroundedAnimationGraph(graph,clipFor,dt,skeleton,mixer,player,{},&floor);
    };
    ASSERT_TRUE(step(.02F));
    EXPECT_EQ(weights.left,1.F);
    EXPECT_EQ(weights.right,0.F);
    ASSERT_TRUE(step(.1F)); // outgoing clip would now have swapped feet
    EXPECT_GT(weights.left,.5F);
    EXPECT_EQ(weights.right,0.F);
    ASSERT_TRUE(step(.15F));
    EXPECT_GT(weights.left,0.F);
    EXPECT_LT(weights.left,.5F);
    EXPECT_EQ(weights.right,0.F);
    ASSERT_TRUE(step(.16F));
    EXPECT_EQ(weights.left,-1.F);
    EXPECT_EQ(weights.right,-1.F);
}

TEST_F(AnimationExternalNodeTest, StopKeepsTheDisplayedHeadingThroughIdleWithoutGroundProbes) {
    skeleton.bones[1].name = "Hips";
    for (auto* clip : {&low,&high}) clip->bones[1].bone = "Hips";
    Math::Quaternion rigBasis, yawed;
    ASSERT_TRUE(Math::TryMakeAxisAngle({1,0,0},-1.5707963F,rigBasis)); // Z-up import
    ASSERT_TRUE(Math::TryMakeAxisAngle({0,0,1},2.23F,yawed));
    for (auto& key : low.bones[1].samples) key.pose.rotation = yawed;
    Register([](int step, const AnimationExternalContext&) -> std::optional<AnimationExternalPlayback> {
        if (step == 0) return AnimationExternalPlayback{Asset::AssetGuid{7U}};
        if (step == 1) {
            AnimationExternalPlayback stop{Asset::AssetGuid{8U},0,1.F,false,.25F};
            stop.poseSettle = stop.keepSettleFacing = true;
            return stop;
        }
        // Seek into the same rest-facing asset, as an idle search may do.
        if (step == 4) return AnimationExternalPlayback{Asset::AssetGuid{8U},.3,1.F,false,.1F};
        return std::nullopt;
    });
    CharacterAnimationMotion motion;
    motion.grounded = true;
    motion.forward = {0,0,-1};
    motion.right = {1,0,0};
    motion.source = Entity{7,1};
    AnimationDriverComponent mixer;
    mixer.processCallback = AnimationProcessCallback::Physics;
    const auto step = [&](float dt) {
        motion.seconds = dt;
        ++motion.sequence;
        EXPECT_TRUE(StepControllerAnimationGraph(graph,clipFor,dt,skeleton,mixer,motion.source,{},nullptr,&motion,&rigBasis));
        const auto model = Math::Multiply(skeleton.pose[0].rotation,skeleton.pose[1].rotation);
        return Math::RotateVector(Math::Multiply(rigBasis,model),{0,1,0});
    };
    const auto target = step(.05F);
    motion.braking = true;
    for (int i = 0; i < 12; ++i) {
        const auto actual = step(.05F);
        EXPECT_NEAR(actual.x,target.x,1e-4F);
        EXPECT_NEAR(actual.z,target.z,1e-4F);
        EXPECT_EQ(graph.rootMotionDelta,Math::Vector3{});
    }
    EXPECT_NEAR(HandHeight(),3.F,1e-5F); // the stop pose did blend in
    motion.braking = false;
    const auto firstMove = step(.025F);
    EXPECT_GT(Math::Dot(firstMove,target),.99F);
    for (int i = 0; i < 5; ++i) step(.05F);
    const auto locomotion = step(.05F);
    EXPECT_NEAR(locomotion.x,0.F,1e-4F);
    EXPECT_NEAR(locomotion.z,-1.F,1e-4F);
}

TEST_F(AnimationExternalNodeTest, RateOnlyHoldsThenAdvancesWithoutSeekingOrRestartingFadeAndEventsAfterIntegration) {
    high.events = {{0.1, "first"}, {0.35, "first_plant"}};
    Register([](const int step, const AnimationExternalContext&) -> std::optional<AnimationExternalPlayback> {
        if (step == 0) return AnimationExternalPlayback{Asset::AssetGuid{7U}};
        if (step == 1) return AnimationExternalPlayback{Asset::AssetGuid{8U}, 0.0, 1.0F, false, 0.2F};
        if (step == 2) return AnimationExternalPlayback{Asset::AssetGuid{8U}, 0.9, 0.0F, true, 1.0F, true};
        if (step == 3) return AnimationExternalPlayback{Asset::AssetGuid{99U}, 0.9, 10.0F, true, 1.0F, true};
        if (step == 4) return AnimationExternalPlayback{Asset::AssetGuid{8U}, 0.0, 3.0F, true, 1.0F, true};
        if (step == 5) return AnimationExternalPlayback{Asset::AssetGuid{8U}, 0.0, -1.0F, true, 1.0F, true};
        return std::nullopt;
    });
    ASSERT_TRUE(Step());
    ASSERT_TRUE(Step());
    EXPECT_NEAR(HandHeight(), 2.0F, 1e-5F);
    EXPECT_EQ(graph.firedEvents, (std::vector<std::string>{"first"}));
    ASSERT_TRUE(Step());
    EXPECT_NEAR(HandHeight(), 3.0F, 1e-5F);
    EXPECT_NEAR(graph.nodeStates[1].externalTimeSeconds, 0.1, 1e-5);
    EXPECT_TRUE(graph.firedEvents.empty());
    EXPECT_FALSE(graph.nodeStates[1].externalLoop);
    ASSERT_TRUE(Step());
    EXPECT_EQ(graph.nodeStates[1].externalClip.value, 8U);
    EXPECT_NEAR(graph.nodeStates[1].externalTimeSeconds, 0.1, 1e-5);
    ASSERT_TRUE(Step());
    EXPECT_NEAR(graph.nodeStates[1].externalTimeSeconds, 0.4, 1e-5);
    EXPECT_EQ(graph.firedEvents, (std::vector<std::string>{"first_plant"}));
    ASSERT_TRUE(Step());
    EXPECT_NEAR(graph.nodeStates[1].externalTimeSeconds, 0.7, 1e-5);
    EXPECT_TRUE(graph.firedEvents.empty());
}


// A planted marker moves backwards in the in-place clip in proportion to
// authored travel. Play it on two measured paths and compare world drift.
TEST_F(AnimationExternalNodeTest, RateControlledStartMatchesAPlantedPointAtTwoMovementSpeedsAfterIntegration) {
    const double authoredSpeed = 1.6;
    high.bones[1].samples.back().pose.position.z = -static_cast<float>(authoredSpeed);
    for (const float travelSpeed : {0.8F, 2.4F}) {
        for (const bool match : {false, true}) {
            ResetAnimationGraph(graph);
            AnimationExternalNodes().Unregister("test.scripted");
            Register([=](const int step, const AnimationExternalContext&) -> std::optional<AnimationExternalPlayback> {
                if (step == 0) return AnimationExternalPlayback{Asset::AssetGuid{8U}, 0.0, 0.0F, false, 0.0F};
                if (step == 1 || match) {
                    const float speed = match ? static_cast<float>(travelSpeed / authoredSpeed) : 1.0F;
                    return AnimationExternalPlayback{Asset::AssetGuid{8U}, 0.0, speed, false, 0.0F, true};
                }
                return std::nullopt;
            });
            constexpr float dt = 1.0F / 60.0F;
            ASSERT_TRUE(Step(dt));
            float worst = 0.0F;
            for (int i = 1; i <= 20; ++i) {
                ASSERT_TRUE(Step(dt));
                const float actorDistance = static_cast<float>(i) * dt * travelSpeed;
                const float footWorld = actorDistance + skeleton.pose[1].position.z;
                worst = std::max(worst, std::abs(footWorld));
            }
            if (match) EXPECT_LT(worst, 0.0001F);
            else EXPECT_GT(worst, 0.2F);
        }
    }
}

TEST_F(AnimationExternalNodeTest, ACutSwitchesAtOnce) {
    Register([](const int step, const AnimationExternalContext&) -> std::optional<AnimationExternalPlayback> {
        AnimationExternalPlayback playback;
        playback.clip = Asset::AssetGuid{step == 0 ? 7U : 8U};
        playback.fadeSeconds = 0.0F;
        return step <= 1 ? std::optional{playback} : std::nullopt;
    });
    ASSERT_TRUE(Step());
    EXPECT_FLOAT_EQ(HandHeight(), 1.0F);
    ASSERT_TRUE(Step());
    EXPECT_FLOAT_EQ(HandHeight(), 3.0F);
}

TEST_F(AnimationExternalNodeTest, ATypeNobodyRegisteredShowsNoPoseAndIsNotAnError) {
    EXPECT_EQ(DescribeAnimationGraphProblem(graph), "");
    EXPECT_FALSE(Step());
    EXPECT_EQ(ValidateAnimationExternalNode(graph.nodes[1]), "");
    EXPECT_EQ(ExplainAnimationExternalNode(graph, 2U), "");
}

TEST_F(AnimationExternalNodeTest, AClipThatIsNotLoadedShowsNoPose) {
    Register([](const int, const AnimationExternalContext&) -> std::optional<AnimationExternalPlayback> {
        AnimationExternalPlayback playback;
        playback.clip = Asset::AssetGuid{99U};
        return playback;
    });
    EXPECT_FALSE(Step());
}

TEST_F(AnimationExternalNodeTest, TheTypeHasItsSayOnTheSettings) {
    Register([](const int, const AnimationExternalContext&) -> std::optional<AnimationExternalPlayback> { return std::nullopt; },
             "needs a database");
    EXPECT_EQ(ValidateAnimationExternalNode(graph.nodes[1]), "needs a database");
    EXPECT_EQ(ValidateAnimationExternalNode(graph.nodes[0]), "") << "only External nodes ask a type";
}

TEST_F(AnimationExternalNodeTest, ParametersAreHandedToTheType) {
    AnimationParameter speed;
    speed.name = "Speed";
    speed.value = 4.5F;
    graph.parameters = {speed};
    float seen = 0.0F;
    Register([&seen](const int, const AnimationExternalContext& context) -> std::optional<AnimationExternalPlayback> {
        seen = context.parameters.at(0).value;
        return std::nullopt;
    });
    (void)Step();
    EXPECT_FLOAT_EQ(seen, 4.5F);
}

TEST_F(AnimationExternalNodeTest, ResettingTheGraphMakesANewInstance) {
    Register([](const int, const AnimationExternalContext&) -> std::optional<AnimationExternalPlayback> { return std::nullopt; });
    (void)Step();
    (void)Step();
    EXPECT_EQ(ExplainAnimationExternalNode(graph, 2U), "step 2");
    ResetAnimationGraph(graph);
    EXPECT_EQ(ExplainAnimationExternalNode(graph, 2U), "");
    (void)Step();
    EXPECT_EQ(ExplainAnimationExternalNode(graph, 2U), "step 1");
}

TEST_F(AnimationExternalNodeTest, CopyingAGraphDoesNotShareAnInstance) {
    Register([](const int, const AnimationExternalContext&) -> std::optional<AnimationExternalPlayback> { return std::nullopt; });
    (void)Step();
    AnimationGraphComponent copy = graph;
    (void)Step();
    EXPECT_EQ(ExplainAnimationExternalNode(graph, 2U), "step 2");
    EXPECT_EQ(ExplainAnimationExternalNode(copy, 2U), "step 1");
}

TEST(AnimationExternalNodeValidationTest, ChecksWhatTheGraphCanCheck) {
    AnimationGraphComponent graph;
    graph.nodes = {Node(1U, Kind::Output, {2U}), Node(2U, Kind::External, {})};
    EXPECT_NE(DescribeAnimationGraphProblem(graph), "") << "an External node needs a type";
    graph.nodes[1].externalType = "plugin.node";
    EXPECT_EQ(DescribeAnimationGraphProblem(graph), "");

    graph.nodes[1].externalParameters = {AnimationExternalParameter{"a", AnimationExternalValueKind::Float, 1.0F, {}},
                                         AnimationExternalParameter{"a", AnimationExternalValueKind::Float, 2.0F, {}}};
    EXPECT_NE(DescribeAnimationGraphProblem(graph), "") << "a name used twice";
    graph.nodes[1].externalParameters[1].name = "b";
    EXPECT_EQ(DescribeAnimationGraphProblem(graph), "");
    graph.nodes[1].externalParameters[1].value = std::nanf("");
    EXPECT_NE(DescribeAnimationGraphProblem(graph), "");
    graph.nodes[1].externalParameters[1].value = 0.0F;
    graph.nodes[1].externalParameters[1].text = "text on a float";
    EXPECT_NE(DescribeAnimationGraphProblem(graph), "");
    graph.nodes[1].externalParameters[1] = AnimationExternalParameter{"b", AnimationExternalValueKind::Text, 0.0F, std::string(600U, 'x')};
    EXPECT_NE(DescribeAnimationGraphProblem(graph), "") << "text over the limit";
    graph.nodes[1].externalParameters[1].text = "ok";
    EXPECT_EQ(DescribeAnimationGraphProblem(graph), "");

    graph.nodes[1].inputs = {0U};
    EXPECT_EQ(DescribeAnimationGraphProblem(graph), "") << "a plugin modifier accepts one pose input";
    graph.nodes[1].inputs = {0U, 0U};
    EXPECT_NE(DescribeAnimationGraphProblem(graph), "") << "external nodes accept at most one pose input";
    graph.nodes[1].inputs.clear();

    AnimationGraphComponent clipGraph;
    clipGraph.nodes[1].externalType = "plugin.node";
    EXPECT_NE(DescribeAnimationGraphProblem(clipGraph), "") << "only External nodes carry a type";
}

TEST(AnimationExternalNodeRegistryTest, RegistersFindsAndRemoves) {
    AnimationExternalNodeRegistry registry;
    EXPECT_FALSE(registry.Register(nullptr));
    const auto type = std::make_shared<ScriptedType>(Script{});
    EXPECT_TRUE(registry.Register(type));
    EXPECT_FALSE(registry.Register(type)) << "the name is taken";
    EXPECT_EQ(registry.Find("test.scripted"), type);
    EXPECT_EQ(registry.Find("other"), nullptr);
    EXPECT_EQ(registry.Count(), 1U);
    EXPECT_TRUE(registry.Unregister("test.scripted"));
    EXPECT_FALSE(registry.Unregister("test.scripted"));
    EXPECT_EQ(registry.Count(), 0U);
}

/// A type that describes its settings, the choices of the second following the first.
class DescribedType final : public IAnimationExternalNodeType {
public:
    [[nodiscard]] std::string_view TypeName() const noexcept override {
        return "test.described";
    }
    [[nodiscard]] std::string Validate(const AnimationGraphNode&) const override {
        return {};
    }
    [[nodiscard]] std::unique_ptr<IAnimationExternalNodeInstance> Create(const AnimationGraphNode&) const override {
        return nullptr;
    }
    [[nodiscard]] std::vector<AnimationExternalField> Fields(const AnimationGraphNode& node) const override {
        AnimationExternalField group;
        group.name = "group";
        group.kind = AnimationExternalField::Kind::Choice;
        group.choices = {"a", "b"};
        group.defaultText = "b";
        AnimationExternalField item;
        item.name = "item";
        item.kind = AnimationExternalField::Kind::Choice;
        const AnimationExternalParameter* chosen = nullptr;
        for (const AnimationExternalParameter& setting : node.externalParameters) {
            chosen = setting.name == "group" ? &setting : chosen;
        }
        item.choices = chosen != nullptr && chosen->text == "a" ? std::vector<std::string>{"a1", "a2"} : std::vector<std::string>{"b1"};
        item.defaultText = item.choices.front();
        AnimationExternalField speed;
        speed.name = "speed";
        speed.kind = AnimationExternalField::Kind::Number;
        speed.minimum = 0.0F;
        speed.maximum = 2.0F;
        speed.defaultNumber = 1.0F;
        AnimationExternalField loop;
        loop.name = "loop";
        loop.kind = AnimationExternalField::Kind::Bool;
        loop.defaultNumber = 1.0F;
        return {group, item, speed, loop};
    }
};

TEST(AnimationExternalFieldTest, TheTextAFieldListIsReadFromKeepsGoodLinesAndDropsTheRest) {
    const std::string text =
        "number\tspeed\tSpeed\tHow fast\t0\t5\t0.5\t1\t\n"
        "bogus\tx\t\t\t\t\t\t\t\n"            // unknown kind
        "text\t\t\t\t\t\t\t\t\n"              // no name
        "text\tspeed\t\t\t\t\t\t\t\n"         // name already given
        "text\tshort\n"                         // too few fields
        "choice\tmode\t\t\t\t\t\t0\tfast\tslow\t\tfast\n"   // an empty choice is left out
        "number\tbad\t\t\t9\t1\t-1\tnan\t\n";            // limits turned round, a bad step and default
    const std::vector<AnimationExternalField> fields = ParseAnimationExternalFields(text);
    ASSERT_EQ(fields.size(), 3U);
    EXPECT_EQ(fields[0].label, "Speed");
    EXPECT_EQ(fields[0].tooltip, "How fast");
    EXPECT_FLOAT_EQ(fields[0].maximum, 5.0F);
    EXPECT_EQ(fields[1].kind, AnimationExternalField::Kind::Choice);
    EXPECT_EQ(fields[1].defaultText, "fast");
    EXPECT_EQ(fields[1].choices, (std::vector<std::string>{"slow", "fast"}));
    EXPECT_FLOAT_EQ(fields[2].minimum, 1.0F);
    EXPECT_FLOAT_EQ(fields[2].maximum, 9.0F);
    EXPECT_FLOAT_EQ(fields[2].step, 0.01F);
    EXPECT_FLOAT_EQ(fields[2].defaultNumber, 1.0F) << "not a number: zero, then into the range";
    EXPECT_TRUE(ParseAnimationExternalFields("").empty());
}

TEST(AnimationExternalFieldTest, HiddenMarkersNeverConsumeTheVisibleFieldBudget) {
    std::string text;
    for (std::size_t i = 0U; i <= kMaximumAnimationExternalHiddenFields; ++i) {
        text += "hidden\thidden" + std::to_string(i) + "\t\t\t\t\t\t\t\n";
    }
    text += "text\thidden0\t\t\t\t\t\t\t\n"; // a duplicate does not consume the visible budget
    for (std::size_t i = 0U; i <= kMaximumAnimationExternalVisibleFields; ++i) {
        text += "text\tvisible" + std::to_string(i) + "\t\t\t\t\t\t\t\n";
    }

    const auto fields = ParseAnimationExternalFields(text);
    ASSERT_EQ(fields.size(), kMaximumAnimationExternalHiddenFields + kMaximumAnimationExternalVisibleFields);
    EXPECT_EQ(fields.front().kind, AnimationExternalField::Kind::Hidden);
    EXPECT_EQ(fields[kMaximumAnimationExternalHiddenFields - 1U].name,
              "hidden" + std::to_string(kMaximumAnimationExternalHiddenFields - 1U));
    EXPECT_EQ(fields[kMaximumAnimationExternalHiddenFields].name, "visible0");
    EXPECT_EQ(fields.back().name, "visible" + std::to_string(kMaximumAnimationExternalVisibleFields - 1U));
}

TEST(AnimationExternalFieldTest, ASettingIsAddedOnceChangedInPlaceAndKeptInItsRange) {
    AnimationGraphNode node;
    node.kind = AnimationGraphNodeKind::External;
    AnimationExternalField speed;
    speed.name = "speed";
    speed.kind = AnimationExternalField::Kind::Number;
    speed.minimum = 0.0F;
    speed.maximum = 2.0F;
    speed.defaultNumber = 1.0F;
    EXPECT_FLOAT_EQ(AnimationExternalNumber(node, speed), 1.0F) << "nothing held: the default";
    EXPECT_TRUE(SetAnimationExternalSetting(node, speed, 5.0F, {}));
    EXPECT_TRUE(SetAnimationExternalSetting(node, speed, 1.5F, {}));
    ASSERT_EQ(node.externalParameters.size(), 1U);
    EXPECT_FLOAT_EQ(AnimationExternalNumber(node, speed), 1.5F);
    EXPECT_TRUE(SetAnimationExternalSetting(node, speed, 9.0F, {}));
    EXPECT_FLOAT_EQ(AnimationExternalNumber(node, speed), 2.0F) << "kept in range";

    AnimationExternalField flag;
    flag.name = "flag";
    flag.kind = AnimationExternalField::Kind::Bool;
    EXPECT_TRUE(SetAnimationExternalSetting(node, flag, 0.7F, {}));
    EXPECT_FLOAT_EQ(AnimationExternalNumber(node, flag), 1.0F);
    EXPECT_TRUE(SetAnimationExternalSetting(node, flag, 0.2F, {}));
    EXPECT_FLOAT_EQ(AnimationExternalNumber(node, flag), 0.0F);

    AnimationExternalField name;
    name.name = "name";
    name.kind = AnimationExternalField::Kind::Choice;
    name.defaultText = "none";
    EXPECT_EQ(AnimationExternalText(node, name), "none");
    EXPECT_TRUE(SetAnimationExternalSetting(node, name, 0.0F, "walk"));
    EXPECT_EQ(AnimationExternalText(node, name), "walk");
    // A setting of another kind (the file was edited by hand) reads as the default and is replaced by the new kind.
    AnimationExternalField asNumber = name;
    asNumber.kind = AnimationExternalField::Kind::Number;
    asNumber.defaultNumber = 3.0F;
    EXPECT_FLOAT_EQ(AnimationExternalNumber(node, asNumber), 3.0F);

    // No more than the limit, and only External nodes take settings.
    AnimationGraphNode full;
    full.kind = AnimationGraphNodeKind::External;
    for (std::size_t i = 0U; i < kMaximumAnimationExternalParameters; ++i) {
        AnimationExternalField each;
        each.name = "n" + std::to_string(i);
        EXPECT_TRUE(SetAnimationExternalSetting(full, each, 0.0F, "x"));
    }
    AnimationExternalField extra;
    extra.name = "extra";
    EXPECT_FALSE(SetAnimationExternalSetting(full, extra, 0.0F, "x"));
    EXPECT_FALSE(SetAnimationExternalSetting(node, AnimationExternalField{}, 0.0F, "x")) << "a field with no name";
    AnimationGraphNode notExternal;
    EXPECT_FALSE(SetAnimationExternalSetting(notExternal, speed, 1.0F, {}));
}

TEST(AnimationExternalFieldTest, ANewNodeOfADescribedTypeHoldsEverySettingAtItsDefault) {
    ASSERT_TRUE(AnimationExternalNodes().Register(std::make_shared<DescribedType>()));
    AnimationGraphNode node;
    ASSERT_TRUE(InitializeAnimationExternalNode(node, "test.described"));
    EXPECT_EQ(node.kind, AnimationGraphNodeKind::External);
    EXPECT_EQ(node.externalType, "test.described");
    ASSERT_EQ(node.externalParameters.size(), 4U);
    const std::vector<AnimationExternalField> fields = DescribeAnimationExternalNode(node);
    ASSERT_EQ(fields.size(), 4U);
    EXPECT_EQ(AnimationExternalText(node, fields[0]), "b");
    EXPECT_EQ(AnimationExternalText(node, fields[1]), "b1");
    EXPECT_FLOAT_EQ(AnimationExternalNumber(node, fields[2]), 1.0F);
    EXPECT_FLOAT_EQ(AnimationExternalNumber(node, fields[3]), 1.0F);

    // The choices of the second follow the first.
    EXPECT_TRUE(SetAnimationExternalSetting(node, fields[0], 0.0F, "a"));
    EXPECT_EQ(DescribeAnimationExternalNode(node)[1].choices, (std::vector<std::string>{"a1", "a2"}));

    const std::vector<std::string> names = AnimationExternalNodes().Names();
    EXPECT_NE(std::ranges::find(names, "test.described"), names.end());
    AnimationGraphNode other;
    EXPECT_TRUE(DescribeAnimationExternalNode(other).empty()) << "not an External node";
    EXPECT_FALSE(InitializeAnimationExternalNode(other, "test.nothing"));
    AnimationExternalNodes().Unregister("test.described");
    EXPECT_TRUE(DescribeAnimationExternalNode(node).empty()) << "the type is gone";
}

} // namespace
} // namespace AE::Scene
