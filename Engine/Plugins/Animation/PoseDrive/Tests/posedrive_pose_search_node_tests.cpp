// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "../Modules/Library/Internal/posedrive_turn_authoring.h"
#include "posedrive_document.h"
#include "posedrive_pose_search_node.h"
#include "posedrive_api.h"

#include "posedrive_database_builder.h"
#include "posedrive_fake_world.h"
#include "posedrive_mirror_table.h"
#include "posedrive_pose_search_fields.h"
#include "posedrive_stop_distance.h"
#include "posedrive_start_distance.h"
#include "../Modules/Runtime/Internal/posedrive_movement_pivot.h"
#include "posedrive_movement_turn.h"
#include "../Modules/Runtime/Internal/posedrive_explicit_turn.h"
#include "posedrive_test_clip.h"
#include "../Modules/Library/Internal/posedrive_live_trace.h"

#include <algorithm>
#include <map>
#include <limits>
#include <set>
#include <string_view>
#include <tuple>
#include <memory>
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

constexpr ClipGuid kSlowGuid = 7U;
constexpr ClipGuid kFastGuid = 8U;

/// A three second clip whose hips travel `speed` metres per second along the character's forward axis.
std::shared_ptr<PlainClip> MakeClip(const std::string& id, const float speed) {
    auto clip = std::make_shared<PlainClip>();
    clip->clipId = id;
    clip->durationSeconds = 3.0;
    clip->conformed = true;
    clip->rest = {Testing::RestBone{"Hips", -1, {0.0F, 1.0F, 0.0F}, {}, {1.0F, 1.0F, 1.0F}},
                  Testing::RestBone{"LeftFoot", 0, {0.2F, -0.9F, 0.0F}, {}, {1.0F, 1.0F, 1.0F}}};
    const LocalTransform start{{0.0F, 1.0F, 0.0F}, {}, {1.0F, 1.0F, 1.0F}};
    const LocalTransform end{{0.0F, 1.0F, 3.0F * speed}, {}, {1.0F, 1.0F, 1.0F}};
    clip->bones = {Testing::Track{"Hips", {{0.0, start}, {3.0, end}}}};
    return clip;
}

PoseSchema MoveSchema() {
    PoseSchema schema;
    schema.id = "node-schema";
    schema.sampleRate = 30.0F;
    schema.rootJoint = "Hips";
    schema.tags = {"walk", "run"};
    FeatureChannel velocity;
    velocity.id = "velocity";
    velocity.kind = ChannelKind::RootVelocity;
    schema.channels = {velocity};
    return schema;
}

/// Where the root will be one second from now: 0.5 m ahead in the slow clip, 2 m in the fast one.
PoseSchema TrajectorySchema() {
    PoseSchema schema = MoveSchema();
    FeatureChannel path;
    path.id = "path";
    path.kind = ChannelKind::TrajectoryPosition;
    path.offsetsSeconds = {1.0F};
    schema.channels = {path};
    return schema;
}

struct Fixture final {
    std::shared_ptr<PlainClip> slow = MakeClip("slow", 0.5F);
    std::shared_ptr<PlainClip> fast = MakeClip("fast", 2.0F);
    std::shared_ptr<PoseDatabase> database;
    std::vector<LibraryClip> bindings{{"slow", kSlowGuid}, {"fast", kFastGuid}};
    PoseSchema schema = MoveSchema();

    bool Build(const Native::Quantization quantization = Native::Quantization::Float32, const bool fastLoops = true) {
        const std::vector<BuildClip> clips{BuildClip{slow.get(), true, 1U, {}}, BuildClip{fast.get(), fastLoops, 2U, {}}};
        BuildOptions options;
        options.quantization = quantization;
        options.index = IndexChoice::VpTree;
        database = std::make_shared<PoseDatabase>();
        return BuildPoseDatabase(schema, clips, options, *database).IsOk();
    }
};

NodeSetting Text(std::string name, std::string text) {
    NodeSetting setting;
    setting.name = std::move(name);
    setting.kind = SettingKind::Text;
    setting.text = std::move(text);
    return setting;
}

NodeSetting Number(std::string name, const float value) {
    NodeSetting setting;
    setting.name = std::move(name);
    setting.kind = SettingKind::Float;
    setting.value = value;
    return setting;
}

std::vector<NodeSetting> Standard() {
    return {Text("database", "moves"), Text("bind.velocity", "move"), Number("searchInterval", 0.1F),
            Number("minimumSwitch", 0.0F), Number("blend", 0.0F)};
}


TEST(PoseDriveStopDistanceTest, ProfileChecksUnitsOrderAndRange) {
    const auto profile = StopDistanceProfile::Parse("0:1.8, 0.5:0.6, 1:0");
    ASSERT_TRUE(profile);
    EXPECT_EQ(profile->EntrySeconds(1.8), 0.0);
    EXPECT_EQ(profile->EntrySeconds(0.6), 0.5);
    EXPECT_EQ(profile->EntrySeconds(0.3), 0.75);
    EXPECT_EQ(profile->EntrySeconds(0.0), 1.0);
    EXPECT_FALSE(profile->EntrySeconds(2.0));
    EXPECT_FALSE(profile->EntrySeconds(-1.0));
    EXPECT_FALSE(profile->EntrySeconds(std::numeric_limits<double>::quiet_NaN()));
    EXPECT_FALSE(StopDistanceEntry::Parse("stop; ; 0:1,1:0"));
    EXPECT_FALSE(StopDistanceEntry::Parse("stop; metres; 0:1,1:1"));
    ASSERT_TRUE(StopDistanceEntry::Parse(" stop ; metres ; 0:1, 1:0 "));
    for (const char* bad : {"0:1", "0:1,0:0", "0:1,1:1", "0:1,1:0.5", "0:inf,1:0", "0:1,1:0,", "0:1,1:0z"}) {
        EXPECT_FALSE(StopDistanceProfile::Parse(bad)) << bad;
    }
}

TEST(PoseDriveStopDistanceTest, ChangesOnlyEntryToSelectedNonLoopingStop) {
    SKIP_WITHOUT_RUST();
    for (const bool loops : {false, true}) {
        Fixture fixture;
        ASSERT_TRUE(fixture.Build(Native::Quantization::Float32, loops));
        auto library = std::make_shared<PoseDatabaseLibrary>();
        ASSERT_TRUE(library->Add("moves", fixture.database, fixture.bindings).IsOk());
        const auto baselineSettings = Standard();
        auto matchedSettings = baselineSettings;
        matchedSettings.push_back(Text("stop.entry", "fast; metres; 0:1.8, 0.5:0.6, 1:0"));
        for (const auto distance : {1.2, 0.3, 2.0, -1.0, std::numeric_limits<double>::quiet_NaN()}) {
            auto baseline = CreatePoseSearchNode(baselineSettings, library, SearchSettings{});
            auto matched = CreatePoseSearchNode(matchedSettings, library, SearchSettings{});
            ASSERT_TRUE(baseline);
            ASSERT_TRUE(matched);
            StepInput in;
            in.deltaSeconds = 0.1F;
            in.playing = true;
            in.playingClip = kSlowGuid;
            in.vectorParameter = [](const std::string&, Math::Vector3& out) { out = {0.0F, 0.0F, 2.0F}; return true; };
            in.numberParameter = [distance](const std::string& name, double& out) {
                out = distance;
                return name == "metres";
            };
            const auto expected = baseline->Step(in);
            const auto actual = matched->Step(in);
            ASSERT_TRUE(expected);
            ASSERT_TRUE(actual);
            EXPECT_EQ(actual->clip, kFastGuid);
            EXPECT_EQ(actual->clip, expected->clip);
            EXPECT_EQ(actual->speed, expected->speed);
            EXPECT_EQ(actual->loop, expected->loop);
            EXPECT_EQ(actual->fadeSeconds, expected->fadeSeconds);
            if (!loops && (distance == 1.2 || distance == 0.3)) {
                EXPECT_NEAR(actual->timeSeconds, distance == 1.2 ? 0.25 : 0.75, 1e-8);
            } else {
                EXPECT_EQ(actual->timeSeconds, expected->timeSeconds);
            }
        }
    }
}

TEST(PoseDriveStopDistanceTest, MissingInputAndAnAlreadyPlayingStopDoNotRetargetTheClock) {
    SKIP_WITHOUT_RUST();
    Fixture fixture;
    ASSERT_TRUE(fixture.Build(Native::Quantization::Float32, false));
    auto library = std::make_shared<PoseDatabaseLibrary>();
    ASSERT_TRUE(library->Add("moves", fixture.database, fixture.bindings).IsOk());
    const auto baselineSettings = Standard();
    auto matchedSettings = baselineSettings;
    matchedSettings.push_back(Text("stop.entry", "fast; metres; 0:1.8, 0.5:0.6, 1:0"));
    StepInput in;
    in.deltaSeconds = 0.1F;
    in.playing = true;
    in.vectorParameter = [](const std::string&, Math::Vector3& out) { out = {0.0F, 0.0F, 2.0F}; return true; };
    for (int scenario = 0; scenario < 3; ++scenario) {
        auto baseline = CreatePoseSearchNode(baselineSettings, library, SearchSettings{});
        auto settings = matchedSettings;
        if (scenario == 2) settings.back().text = "fast; metres; 0:1.8, 0.5:0.6, 100:0";
        auto matched = CreatePoseSearchNode(settings, library, SearchSettings{});
        ASSERT_TRUE(baseline);
        ASSERT_TRUE(matched);
        in.playingClip = scenario == 1 ? kFastGuid : kSlowGuid;
        in.playingTimeSeconds = scenario == 1 ? 0.8 : 0.0;
        in.numberParameter = [scenario](const std::string&, double& out) { out = 1.2; return scenario != 0; };
        const auto expected = baseline->Step(in);
        const auto actual = matched->Step(in);
        ASSERT_EQ(actual.has_value(), expected.has_value());
        if (actual) {
            EXPECT_EQ(actual->clip, expected->clip);
            EXPECT_EQ(actual->timeSeconds, expected->timeSeconds);
        }
    }
}


TEST(PoseDriveStartDistanceTest, UsesCumulativeDistanceForSameClipRateAndRecoversAtHandoff) {
    SKIP_WITHOUT_RUST();
    Fixture fixture;
    ASSERT_TRUE(fixture.Build(Native::Quantization::Float32, false));
    auto library = std::make_shared<PoseDatabaseLibrary>();
    ASSERT_TRUE(library->Add("moves", fixture.database, fixture.bindings).IsOk());
    auto configured = Standard();
    configured.push_back(Text("start.distance", "fast; metres; 3; 0:0, 0.25:0.3, 0.75:1.2"));
    for (const bool supports : {false, true}) {
        auto node = CreatePoseSearchNode(configured, library, SearchSettings{});
        ASSERT_TRUE(node);
        StepInput in;
        in.supportsRateOnly = supports;
        in.deltaSeconds = 0.1F;
        in.playing = true;
        in.playingClip = kSlowGuid;
        in.vectorParameter = [](const std::string&, Math::Vector3& out) { out = {0, 0, 2}; return true; };
        double distance = 0.0;
        in.numberParameter = [&](const std::string&, double& out) { out = distance; return true; };
        auto result = node->Step(in);
        ASSERT_TRUE(result);
        EXPECT_EQ(result->clip, kFastGuid);
        EXPECT_FALSE(result->rateOnly);
        if (!supports) {
            EXPECT_FLOAT_EQ(result->speed, 1.0F);
            continue;
        }
        EXPECT_EQ(result->timeSeconds, 0.0);
        EXPECT_FLOAT_EQ(result->speed, 0.0F);
        in.playingClip = kFastGuid;
        result = node->Step(in);
        ASSERT_TRUE(result && result->rateOnly);
        EXPECT_FLOAT_EQ(result->speed, 0.0F);  // no physical movement
        distance = 0.3;
        result = node->Step(in);
        ASSERT_TRUE(result && result->rateOnly);
        EXPECT_FLOAT_EQ(result->speed, 2.5F);
        in.playingTimeSeconds = 0.25;
        result = node->Step(in);
        ASSERT_TRUE(result && result->rateOnly);
        EXPECT_FLOAT_EQ(result->speed, 0.0F);  // repeated cumulative snapshot
        auto jumped = node->Clone();
        distance = 1.2;
        const auto bounded = jumped->Step(in);
        ASSERT_TRUE(bounded && bounded->rateOnly);
        EXPECT_FLOAT_EQ(bounded->speed, 3.0F);
        auto dropped = node->Clone();
        distance = -1.0;
        const auto fallback = dropped->Step(in);
        ASSERT_TRUE(fallback && fallback->rateOnly);
        EXPECT_FLOAT_EQ(fallback->speed, 1.0F);
        distance = 0.75;
        result = node->Step(in);
        ASSERT_TRUE(result && result->rateOnly);
        EXPECT_FLOAT_EQ(result->speed, 2.5F);
        in.playingTimeSeconds = 0.5;
        distance = 20;
        result = node->Step(in);
        ASSERT_TRUE(result && result->rateOnly);
        EXPECT_FLOAT_EQ(result->speed, 2.5F);  // clamp to the end of the authored window
        in.playingTimeSeconds = 0.75;
        result = node->Step(in);
        ASSERT_TRUE(result && result->rateOnly);
        EXPECT_FLOAT_EQ(result->speed, 1.0F);  // normal playrate after handoff
    }
}

TEST(PoseDriveStartDistanceTest, ValidatesDistanceCurveAndRate) {
    const auto settings = StartDistanceSettings::Parse("Run; Moved; 3; 0:0, 0.4:0.3, 1:1.3");
    ASSERT_TRUE(settings);
    EXPECT_NEAR(settings->profile.SecondsAt(0.8), 0.7, 1e-6);
    for (const char* bad : {"Run; Moved; 0; 0:0, 1:1", "Run; Moved; 3; 0:1, 1:2", "Run; Moved; 3; 0:0, 1:0"}) {
        EXPECT_FALSE(StartDistanceSettings::Parse(bad)) << bad;
    }
}


TEST(PoseDriveStopDistanceTest, FollowRateAdjustsWithoutRewindingWhenNewPredictionGrows) {
    SKIP_WITHOUT_RUST();
    Fixture fixture;
    ASSERT_TRUE(fixture.Build(Native::Quantization::Float32, false));
    auto library = std::make_shared<PoseDatabaseLibrary>();
    ASSERT_TRUE(library->Add("moves", fixture.database, fixture.bindings).IsOk());
    auto settings = Standard();
    settings.push_back(Text("stop.entry", "fast; metres; 2; 0:1.8, 0.5:0.6, 1:0"));
    for (const bool modern : {false, true}) {
        auto node = CreatePoseSearchNode(settings, library, SearchSettings{});
        ASSERT_TRUE(node);
        StepInput in;
        in.deltaSeconds = 0.1F;
        in.playing = true;
        in.playingClip = kSlowGuid;
        in.supportsRateOnly = modern;
        in.vectorParameter = [](const std::string&, Math::Vector3& out) { out = {0, 0, 2}; return true; };
        double remaining = 1.2;
        in.numberParameter = [&](const std::string&, double& out) { out = remaining; return true; };
        auto result = node->Step(in);
        ASSERT_TRUE(result);
        EXPECT_FALSE(result->rateOnly);
        EXPECT_EQ(result->clip, kFastGuid);
        EXPECT_NEAR(result->timeSeconds, 0.25, 1e-6);
        EXPECT_FLOAT_EQ(result->speed, modern ? 0.F : 1.F);
        if (!modern) continue;
        in.playingClip = kFastGuid;
        in.playingTimeSeconds = .25;
        remaining = .6;
        result = node->Step(in);
        ASSERT_TRUE(result && result->rateOnly);
        EXPECT_FLOAT_EQ(result->speed, 2.F);
        in.playingTimeSeconds = .45;
        remaining = 1.2;
        result = node->Step(in);
        ASSERT_TRUE(result && result->rateOnly);
        EXPECT_FLOAT_EQ(result->speed, 0.F);
        remaining = 0;
        result = node->Step(in);
        ASSERT_TRUE(result && result->rateOnly);
        EXPECT_FLOAT_EQ(result->speed, 2.F);
        in.playingTimeSeconds = .65;
        remaining = -1;
        result = node->Step(in);
        ASSERT_TRUE(result && result->rateOnly);
        EXPECT_FLOAT_EQ(result->speed, 1.F);
    }
}

TEST(PoseDriveStartDistanceTest, LateStartKeepsInitialFramesAndCatchesUpAtBoundedRate) {
    SKIP_WITHOUT_RUST();
    Fixture fixture;
    ASSERT_TRUE(fixture.Build(Native::Quantization::Float32, false));
    auto library = std::make_shared<PoseDatabaseLibrary>();
    ASSERT_TRUE(library->Add("moves", fixture.database, fixture.bindings).IsOk());
    auto settings = Standard();
    settings.push_back(Text("start.distance", "fast; metres; 3; 0:0, 0.25:0.3, 0.75:1.2"));
    auto node = CreatePoseSearchNode(settings, library, SearchSettings{});
    ASSERT_TRUE(node);
    StepInput in;
    in.deltaSeconds = .1F;
    in.playing = true;
    in.playingClip = kSlowGuid;
    in.supportsRateOnly = true;
    in.numberParameter = [](const std::string&, double& out) { out = .75; return true; };
    in.vectorParameter = [](const std::string&, Math::Vector3& out) { out = {0, 0, 2}; return true; };
    auto result = node->Step(in);
    ASSERT_TRUE(result);
    EXPECT_FALSE(result->rateOnly);
    EXPECT_EQ(result->timeSeconds, 0.0);
    EXPECT_EQ(result->clip, kFastGuid);
    in.playingClip = kFastGuid;
    result = node->Step(in);
    ASSERT_TRUE(result && result->rateOnly);
    EXPECT_FLOAT_EQ(result->speed, 3.F);
}


TEST(PoseDriveMovementPivotTest, UsesSignedAngleInOneFrameAndRejectsIdleAndAboutFace) {
    const auto config = MovementPivot::Parse("current; intent; grounded; left; right; .42; .8; 60; 35; 120");
    ASSERT_TRUE(config);
    EXPECT_NEAR(*config->Angle({0, 2}, {2, 0}), 90, 1e-8);
    EXPECT_NEAR(*config->Angle({0, 2}, {-2, 0}), -90, 1e-8);
    EXPECT_NEAR(*config->Angle({2, 0}, {0, -2}), 90, 1e-8);
    EXPECT_FALSE(config->Angle({0, 0}, {2, 0}));
    EXPECT_FALSE(config->Angle({0, 2}, {0, .1F}));
    EXPECT_NEAR(std::abs(*config->Angle({0, 2}, {0, -2})), 180, 1e-8);
    EXPECT_FALSE(MovementPivot::Parse("current; intent; grounded; left; right; .42; .8; 60; 80; 120"));
}

TEST(PoseDriveMovementPivotTest, ChoosesCutOnceHoldsThroughBrakingAndRearmsOnAlignment) {
    SKIP_WITHOUT_RUST();
    auto run = MakeClip("run", 2.F);
    auto left = MakeClip("left", 1.F);
    auto right = MakeClip("right", 1.F);
    const auto db = std::make_shared<PoseDatabase>();
    const std::vector<BuildClip> assets{{run.get(), true, 0, {}}, {left.get(), false, 0, {}}, {right.get(), false, 0, {}}};
    ASSERT_TRUE(BuildPoseDatabase(MoveSchema(), assets, BuildOptions{}, *db).IsOk());
    auto library = std::make_shared<PoseDatabaseLibrary>();
    ASSERT_TRUE(library->Add("moves", db, std::vector<LibraryClip>{{"run", 10U}, {"left", 11U}, {"right", 12U}}).IsOk());
    auto settings = Standard();
    settings.push_back(Text("pivot.motion", "actual; wanted; on_ground; left; right; .42; .8; 60; 35; 120"));
    auto node = CreatePoseSearchNode(settings, library, SearchSettings{});
    ASSERT_TRUE(node);
    StepInput in;
    in.deltaSeconds = .1F;
    Math::Vector3 current{0,0,2.F}, wanted{0,0,2.F};
    double grounded = 1;
    in.vectorParameter = [&](const std::string& name, Math::Vector3& out) {
        out = name == "actual" ? current : name == "wanted" ? wanted : Math::Vector3{0,0,2.F};
        return true;
    };
    in.numberParameter = [&](const std::string& name, double& out) {
        out = grounded;
        return name == "on_ground";
    };
    auto result = node->Step(in);
    ASSERT_TRUE(result);
    EXPECT_EQ(result->clip, 10U);
    in.playing = true;
    in.playingClip = 10U;
    in.playingTimeSeconds = .1;
    wanted = {0,0,-2};
    EXPECT_FALSE(node->Step(in));
    wanted = {2,0,0};
    grounded = 0;
    EXPECT_FALSE(node->Step(in));
    grounded = 1;
    result = node->Step(in);
    ASSERT_TRUE(result);
    EXPECT_EQ(result->clip, 12U);
    EXPECT_EQ(result->timeSeconds, 0.0);
    EXPECT_FALSE(result->loop || result->rateOnly);
    EXPECT_EQ(node->LastDecision().reason, PoseSearchReason::MovementPivot);
    in.playingClip = 12U;
    in.playingTimeSeconds = .20;
    current = {0,0,0};
    wanted = {-2,0,0};
    EXPECT_FALSE(node->Step(in));  // no new pick mid-plant despite braking/reversal
    in.playingTimeSeconds = .419;
    EXPECT_FALSE(node->Step(in));
    in.playingTimeSeconds = .42;
    result = node->Step(in);
    ASSERT_TRUE(result);
    EXPECT_EQ(result->clip, 10U);
    in.playingClip = 10U;
    in.playingTimeSeconds = .1;
    current = {0,0,2};
    EXPECT_FALSE(node->Step(in));  // not rearmed yet
    wanted = {0,0,2};
    EXPECT_FALSE(node->Step(in));  // aligned, ready for a new cut
    wanted = {-2,0,0};
    result = node->Step(in);
    ASSERT_TRUE(result);
    EXPECT_EQ(result->clip, 11U);
    in.playingClip = 11U;
    in.playingTimeSeconds = .1;
    grounded = 0;
    result = node->Step(in);
    ASSERT_TRUE(result);
    EXPECT_EQ(result->clip, 10U);  // leave an airborne pivot immediately
}

struct AutoMovementFixture final {
    std::shared_ptr<PoseDatabaseLibrary> library = std::make_shared<PoseDatabaseLibrary>();
    StepInput input;
    ControllerMotion sample;
    bool Build() {
        auto base = MakeClip("locomotion", 2.F), start = MakeClip("start", 0.F), stop = MakeClip("stop", 0.F);
        auto left = MakeClip("left", 0.F), right = MakeClip("right", 0.F);
        const auto db = std::make_shared<PoseDatabase>();
        const std::vector<BuildClip> clips{{base.get(),true,0,{}},{start.get(),false,0,{}},{stop.get(),false,0,{}},
            {left.get(),false,0,{}},{right.get(),false,0,{}}};
        input.deltaSeconds = .02F;
        input.supportsRateOnly = true;
        sample.source = 42;
        sample.seconds = input.deltaSeconds;
        sample.grounded = true;
        // Actor rotated 90° in world space: forward is +X and right is +Z.
        sample.right = {0,0,1};
        sample.forward = {1,0,0};
        return BuildPoseDatabase(MoveSchema(), clips, BuildOptions{}, *db).IsOk() &&
            library->Add("moves",db,std::vector<LibraryClip>{{"locomotion",10},{"start",11},{"stop",12},
                {"left",13},{"right",14}}).IsOk();
    }
    std::vector<NodeSetting> Settings() const {
        return {Text("database","moves"),Text("movement.input","Auto (Player Controller)"),
                Text("auto.start","start"),Text("auto.startCurve","0:0, .5:.5, 1:1"),
                Text("auto.stop","stop"),Text("auto.stopCurve","0:1, .5:.5, 1:0"),
                Text("auto.left","left"),Text("auto.right","right"),Number("minimumSwitch",0)};
    }
    std::optional<Playback> Step(PoseSearchNode& node,Math::Vector3 actual,Math::Vector3 desired,float remaining=0.F) {
        ++sample.sequence;
        sample.actual = actual;
        sample.desired = desired;
        sample.braking = desired == Math::Vector3{};
        sample.remaining = remaining;
        sample.travel = {actual.x*sample.seconds,0,actual.z*sample.seconds};
        sample.position.x += sample.travel.x;
        sample.position.z += sample.travel.z;
        input.controllerMotion = sample;
        auto change = node.Step(input);
        if (change && !change->rateOnly) {
            input.playing = true;
            input.playingClip = change->clip;
            input.playingTimeSeconds = change->timeSeconds;
        }
        return change;
    }
};

TEST(PoseDriveAutoMovement, CommittedDirectionWakesOneSearchWithoutReplayingContactFrames) {
    SKIP_WITHOUT_RUST();
    AutoMovementFixture f;
    const auto forwardClip=MakeClip("forward gait",2.F), leftClip=MakeClip("left gait",0.F),
        rightClip=MakeClip("right gait",0.F);
    leftClip->bones.front().samples.back().pose.position.x=-6.F;
    rightClip->bones.front().samples.back().pose.position.x=6.F;
    auto schema=TrajectorySchema();
    schema.channels.front().weight=.25F; // keep continuity, favor the predicted path
    const auto db=std::make_shared<PoseDatabase>();
    const auto built=BuildPoseDatabase(schema,std::vector<BuildClip>{{forwardClip.get(),true,0,{}},
        {leftClip.get(),true,0,{}},{rightClip.get(),true,0,{}}},BuildOptions{},*db);
    ASSERT_TRUE(built.IsOk()) << built.message;
    ASSERT_TRUE(f.library->Add("moves",db,std::vector<LibraryClip>{{"forward gait",10U},
        {"left gait",11U},{"right gait",12U}}).IsOk());
    f.input.deltaSeconds=f.sample.seconds=1.F/60.F;
    f.sample.source=42;
    f.sample.grounded=true;
    f.sample.forward={0,0,1};
    f.sample.right={1,0,0};
    f.input.supportsPoseSettle=true;

    const auto node=CreatePoseSearchNode({Text("database","moves"),Text("movement.input","Auto (Player Controller)"),
        NodeSetting{"motion.context",SettingKind::Bool,1.F,{}},Number("searchInterval",1.F),
        Number("minimumSwitch",1.F),Number("blend",.2F)},f.library,SearchSettings{});
    ASSERT_TRUE(node);
    const Math::Vector3 fwd{0,0,2}, left{-2,0,0}, right{2,0,0};
    auto play=f.Step(*node,fwd,fwd); ASSERT_TRUE(play); EXPECT_EQ(play->clip,10U);
    EXPECT_FALSE(f.Step(*node,fwd,fwd));
    const auto initial=node->Searches();
    EXPECT_FALSE(f.Step(*node,fwd,left)); // one-frame input spike
    EXPECT_FALSE(f.Step(*node,fwd,fwd));
    EXPECT_EQ(node->Searches(),initial);

    EXPECT_FALSE(f.Step(*node,fwd,left));
    play=f.Step(*node,fwd,left); // actual momentum still forward
    ASSERT_TRUE(play);
    EXPECT_EQ(play->clip,11U);
    EXPECT_EQ(node->Searches(),initial+1U);
    EXPECT_FLOAT_EQ(play->fadeSeconds,.10F);
    EXPECT_TRUE(play->poseSettle);
    EXPECT_FALSE(play->plantedSettle); // not a fabricated stance; downstream Foot Plant owns contact
    for (int i=0;i<4;++i) EXPECT_FALSE(f.Step(*node,left,left));
    EXPECT_EQ(node->Searches(),initial+1U);

    EXPECT_FALSE(f.Step(*node,left,right));
    play=f.Step(*node,left,right);
    ASSERT_TRUE(play); EXPECT_EQ(play->clip,12U);
    EXPECT_EQ(node->Searches(),initial+2U);
    for (int i=0;i<4;++i) EXPECT_FALSE(f.Step(*node,right,right));
    EXPECT_EQ(node->Searches(),initial+2U);
    // Neither a suspended sample nor an in-air steering change is a new
    // grounded edge. No burst of searches across a teleport/landing.
    f.sample.grounded=false;
    for (int i=0;i<4;++i) EXPECT_FALSE(f.Step(*node,right,left));
    f.sample.grounded=true;
    f.sample.position.x+=2.F;
    for (int i=0;i<4;++i) EXPECT_FALSE(f.Step(*node,right,left));
    EXPECT_EQ(node->Searches(),initial+2U);
}

TEST(PoseDriveAutoMovement, ColdLocomotionSelectionKeepsItsEntryFrameUntilTheClipLoads) {
    SKIP_WITHOUT_RUST();
    AutoMovementFixture f;
    ASSERT_TRUE(f.Build());
    auto node=CreatePoseSearchNode({Text("database","moves"),Text("movement.input","Auto (Player Controller)"),
        Number("searchInterval",0.F)},f.library,SearchSettings{});
    ASSERT_TRUE(node);
    const Math::Vector3 forward{2,0,0};
    const auto first=f.Step(*node,forward,forward);
    ASSERT_TRUE(first);
    f.input.playing=false; // the host knows the GUID but has no evaluated pose yet
    const auto searches=node->Searches();
    for (unsigned i=0;i<8;++i) {
        EXPECT_FALSE(f.Step(*node,forward,forward));
        EXPECT_EQ(node->Searches(),searches);
    }
    f.input.playing=true;
    f.input.playingTimeSeconds=first->timeSeconds+.02;
    EXPECT_FALSE(f.Step(*node,forward,forward));
    EXPECT_GT(node->Searches(),searches);

    // Broken loads must not keep the graph waiting indefinitely.
    f.input.playing=false;
    auto retry=f.Step(*node,forward,forward);
    ASSERT_TRUE(retry);
    f.input.playing=false;
    for (unsigned i=0;i<17;++i) EXPECT_FALSE(f.Step(*node,forward,forward));
    EXPECT_TRUE(f.Step(*node,forward,forward));
}

TEST(PoseDriveAutoMovement, ControllerTrajectoryKeepsActualPastAndResetsOnTeleport) {
    SKIP_WITHOUT_RUST();
    AutoMovementFixture f;
    auto schema=TrajectorySchema();
    schema.channels.back().offsetsSeconds={-.2F,.5F};
    const auto clip=MakeClip("locomotion",2.F);
    const auto db=std::make_shared<PoseDatabase>();
    ASSERT_TRUE(BuildPoseDatabase(schema,std::vector<BuildClip>{{clip.get(),true,0,{}}},BuildOptions{},*db).IsOk());
    ASSERT_TRUE(f.library->Add("moves", db,std::vector<LibraryClip>{{"locomotion",10U}}).IsOk());
    f.input.deltaSeconds=f.sample.seconds=.05F;
    f.sample.source=42;
    f.sample.grounded=true;
    f.sample.forward={1,0,0};
    f.sample.right={0,0,-1};
    auto node=CreatePoseSearchNode({Text("database","moves"),Text("movement.input","Auto (Player Controller)"),
        NodeSetting{"history.controller",SettingKind::Bool,1.F,{}},Number("searchInterval",0.F)},
        f.library,SearchSettings{});
    ASSERT_TRUE(node);
    node->SetTraceCapture(true);
    for (int i=0;i<8;++i) f.Step(*node,{2,0,0},{2,0,0});
    const auto* frame=node->LastTraceFrame();
    ASSERT_NE(frame,nullptr);
    ASSERT_EQ(frame->queryPath.size(),2U);
    EXPECT_NEAR(frame->queryPath[0].position[0],0.F,.001F);
    EXPECT_NEAR(frame->queryPath[0].position[1],-.4F,.001F);
    EXPECT_NEAR(frame->queryPath[1].position[1],1.F,.001F);
    f.sample.position.x+=20.F;
    f.Step(*node,{2,0,0},{2,0,0});
    frame=node->LastTraceFrame();
    ASSERT_NE(frame,nullptr);
    EXPECT_NE(frame->message.find("recorded path does not reach"),std::string::npos);
}

TEST(PoseDriveAutoMovement, OneDatabaseUsesControllerStartStopAndPivotWithoutNodeSlots) {
    SKIP_WITHOUT_RUST();
    AutoMovementFixture f;
    const auto gait=MakeClip("cycle",2.F), start=MakeClip("push off",1.F), stop=MakeClip("brake",1.F),
        right=MakeClip("cut right",2.F), rear=MakeClip("reverse left",2.F), small=MakeClip("soft steer",2.F);
    const std::vector<BuildClip> clips{{gait.get(),true,0,{}},{start.get(),false,0,{}},{stop.get(),false,0,{}},
        {right.get(),false,0,{}},{rear.get(),false,0,{}},{small.get(),false,0,{}}};
    const auto db=std::make_shared<PoseDatabase>();
    ASSERT_TRUE(BuildPoseDatabase(MoveSchema(),clips,BuildOptions{},*db).IsOk());
    ASSERT_TRUE(f.library->Add("moves",db,std::vector<LibraryClip>{
        {"cycle",10},{"push off",11,{"motion.phase=4","motion.speed=1..6","motion.entry=0..0.1"}},
        {"brake",12,{"motion.phase=5","motion.speed=1..6","motion.entry=.2..0.4"}},
        {"cut right",13,{"motion.phase=6","motion.angle=60..120","motion.entry=.1..0.2"}},
        {"reverse left",14,{"motion.phase=6","motion.angle=-180..-150","motion.entry=.3..0.5"}},
        {"soft steer",15,{"motion.phase=6","motion.angle=10..20","motion.entry=0..0.1"}}}).IsOk());
    f.input.deltaSeconds=f.sample.seconds=.02F;
    f.sample.source=42;
    f.sample.grounded=true;
    f.sample.forward={1,0,0};
    f.sample.right={0,0,-1};
    f.input.supportsPoseSettle=true;
    const auto node=CreatePoseSearchNode({Text("database","moves"),Text("movement.input","Auto (Player Controller)"),
        NodeSetting{"motion.context",SettingKind::Bool,1.F,{}},Number("searchInterval",1.F)},f.library,SearchSettings{});
    ASSERT_TRUE(node);
    const Math::Vector3 forward{2,0,0}, rightward{0,0,-2}, back{-2,0,0};
    auto play=f.Step(*node,{},{}); ASSERT_TRUE(play); EXPECT_EQ(play->clip,10U);
    play=f.Step(*node,{},forward); ASSERT_TRUE(play); EXPECT_EQ(play->clip,11U);
    EXPECT_FALSE(f.Step(*node,forward,forward));
    f.input.playingTimeSeconds=3.1;
    play=f.Step(*node,forward,forward); ASSERT_TRUE(play); EXPECT_EQ(play->clip,10U);

    play=f.Step(*node,forward,rightward); ASSERT_TRUE(play); EXPECT_EQ(play->clip,13U);
    EXPECT_GE(play->timeSeconds,.099); EXPECT_LE(play->timeSeconds,.201);
    f.input.playingTimeSeconds+=.05;
    play=f.Step(*node,forward,{}); ASSERT_TRUE(play); EXPECT_EQ(play->clip,12U);
    EXPECT_TRUE(play->poseSettle);
    EXPECT_GE(play->timeSeconds,.199); EXPECT_LE(play->timeSeconds,.401);
    f.input.playingTimeSeconds=3.1;
    play=f.Step(*node,{},{}); ASSERT_TRUE(play); EXPECT_EQ(play->clip,10U);

    play=f.Step(*node,forward,forward); ASSERT_TRUE(play); EXPECT_EQ(play->clip,11U);
    f.input.playingTimeSeconds=3.1;
    play=f.Step(*node,forward,forward); ASSERT_TRUE(play); EXPECT_EQ(play->clip,10U);
    play=f.Step(*node,forward,{1.93F,0,-.52F}); ASSERT_TRUE(play); EXPECT_EQ(play->clip,15U);
    f.input.playingTimeSeconds=3.1;
    play=f.Step(*node,forward,forward); ASSERT_TRUE(play); EXPECT_EQ(play->clip,10U);
    play=f.Step(*node,forward,back); ASSERT_TRUE(play); EXPECT_EQ(play->clip,14U);
    EXPECT_GE(play->timeSeconds,.299); EXPECT_LE(play->timeSeconds,.501);
}

TEST(PoseDriveAutoMovement, ReplansAPivotOnceForConfirmedHeadingUsingItsOriginalApproach) {
    SKIP_WITHOUT_RUST();
    AutoMovementFixture f;
    const auto gait=MakeClip("gait",2.F), right=MakeClip("90 right",0.F), diagonal=MakeClip("135 right",0.F);
    const std::vector<BuildClip> clips{{gait.get(),true,0,{}},{right.get(),false,0,{}},{diagonal.get(),false,0,{}}};
    const auto db=std::make_shared<PoseDatabase>();
    ASSERT_TRUE(BuildPoseDatabase(MoveSchema(),clips,BuildOptions{},*db).IsOk());
    ASSERT_TRUE(f.library->Add("moves",db,std::vector<LibraryClip>{
        {"gait",10},
        {"90 right",11,{"motion.phase=6","motion.angle=70..110","motion.entry=.5..0.8"}},
        {"135 right",12,{"motion.phase=6","motion.angle=115..150","motion.entry=.1..0.3"}}}).IsOk());
    f.input.deltaSeconds=f.sample.seconds=.02F;
    f.sample.source=42;
    f.sample.grounded=true;
    f.sample.forward={0,0,1};
    f.sample.right={1,0,0};
    f.input.supportsPoseSettle=true;
    const auto node=CreatePoseSearchNode({Text("database","moves"),Text("movement.input","Auto (Player Controller)"),
        NodeSetting{"motion.context",SettingKind::Bool,1.F,{}},Number("searchInterval",1.F)},f.library,SearchSettings{});
    ASSERT_TRUE(node);
    const Math::Vector3 forward{0,0,2}, lateral{2,0,0}, backDiagonal{1.41F,0,-1.41F};
    auto play=f.Step(*node,forward,forward); ASSERT_TRUE(play); EXPECT_EQ(play->clip,10U);
    play=f.Step(*node,forward,lateral); ASSERT_TRUE(play) << node->Explain(); EXPECT_EQ(play->clip,11U);
    EXPECT_GE(play->timeSeconds,.499);
    EXPECT_LE(play->timeSeconds,.801);
    EXPECT_FALSE(f.Step(*node,lateral,backDiagonal));   // unconfirmed
    EXPECT_FALSE(f.Step(*node,lateral,lateral));        // ignore one-tick spike
    EXPECT_FALSE(f.Step(*node,lateral,backDiagonal));   // start confirmation again
    play=f.Step(*node,lateral,backDiagonal);
    ASSERT_TRUE(play) << node->Explain(); EXPECT_EQ(play->clip,12U);
    EXPECT_TRUE(play->poseSettle);
    EXPECT_GE(play->timeSeconds,.099);
    EXPECT_LE(play->timeSeconds,.301);
    EXPECT_FALSE(f.Step(*node,backDiagonal,backDiagonal));
    // New request has no valid cut relative to original forward approach.
    EXPECT_FALSE(f.Step(*node,backDiagonal,Math::Vector3{0,0,-2}));
    EXPECT_FALSE(f.Step(*node,backDiagonal,Math::Vector3{0,0,-2}));
    EXPECT_FALSE(f.Step(*node,backDiagonal,Math::Vector3{0,0,-2}));
}

TEST(PoseDriveAutoMovement, PivotRulesDistinguishTravelOnBothSidesOfTheBackwardSeam) {
    SKIP_WITHOUT_RUST();
    for (const float side : {-1.F,1.F}) {
        AutoMovementFixture f;
        const auto gait=MakeClip("gait",0.F), wrong=MakeClip("wrong exit",0.F), turn=MakeClip("back cut",0.F);
        const auto db=std::make_shared<PoseDatabase>();
        ASSERT_TRUE(BuildPoseDatabase(MoveSchema(),std::vector<BuildClip>{
            {gait.get(),true,0,{}},{wrong.get(),false,0,{}},{turn.get(),false,0,{}}},BuildOptions{},*db).IsOk());
        ASSERT_TRUE(f.library->Add("moves",db,std::vector<LibraryClip>{
            {"gait",10},
            {"wrong exit",11,{"motion.phase=6","motion.angle=-100..100","motion.fromYaw=155..205",
                              side>0.F ? "motion.toYaw=-150..-120" : "motion.toYaw=120..150"}},
            {"back cut",12,{"motion.phase=6","motion.angle=-100..100","motion.fromYaw=155..205",
                            side>0.F ? "motion.toYaw=120..150" : "motion.toYaw=-150..-120"}}}).IsOk());
        f.input.deltaSeconds=f.sample.seconds=.02F;
        f.sample.forward={0,0,1};
        f.sample.right={1,0,0};
        f.sample.source=42;
        f.sample.grounded=true;
        const auto node=CreatePoseSearchNode({Text("database","moves"),Text("movement.input","Auto (Player Controller)"),
            NodeSetting{"motion.context",SettingKind::Bool,1.F,{}}},f.library,SearchSettings{});
        ASSERT_TRUE(node);
        const Math::Vector3 back{.02F*side,0,-2}, diagonal{1.41F*side,0,-1.41F};
        ASSERT_TRUE(f.Step(*node,back,back));
        const auto play=f.Step(*node,back,diagonal);
        ASSERT_TRUE(play) << node->Explain();
        EXPECT_EQ(play->clip,12U);
    }
}

TEST(PoseDriveAutoMovement, ConfirmedSecondCutUsesWhereThePlayerIsActuallyTraveling) {
    SKIP_WITHOUT_RUST();
    AutoMovementFixture f;
    const auto gait=MakeClip("gait",0.F), left=MakeClip("forward left",0.F),
        wrong=MakeClip("forward right",0.F), recut=MakeClip("left to right",0.F);
    const auto db=std::make_shared<PoseDatabase>();
    ASSERT_TRUE(BuildPoseDatabase(MoveSchema(),std::vector<BuildClip>{
        {gait.get(),true,0,{}},{left.get(),false,0,{}},{wrong.get(),false,0,{}},{recut.get(),false,0,{}}},BuildOptions{},*db).IsOk());
    ASSERT_TRUE(f.library->Add("moves",db,std::vector<LibraryClip>{
        {"gait",10},{"forward left",11,{"motion.phase=6","motion.angle=-60..-30","motion.fromYaw=-15..15"}},
        {"forward right",12,{"motion.phase=6","motion.angle=30..60","motion.fromYaw=-15..15"}},
        {"left to right",13,{"motion.phase=6","motion.angle=70..110","motion.fromYaw=-60..-30","motion.toYaw=30..60"}}}).IsOk());
    f.input.deltaSeconds=f.sample.seconds=.02F;
    f.sample.forward={0,0,1};
    f.sample.right={1,0,0};
    f.sample.source=42;
    f.sample.grounded=true;
    f.input.supportsPoseSettle=true;
    const auto node=CreatePoseSearchNode({Text("database","moves"),Text("movement.input","Auto (Player Controller)"),
        NodeSetting{"motion.context",SettingKind::Bool,1.F,{}}},f.library,SearchSettings{});
    ASSERT_TRUE(node);
    const Math::Vector3 forward{0,0,2}, leftward{-1.41F,0,1.41F}, rightward{1.41F,0,1.41F};
    ASSERT_TRUE(f.Step(*node,forward,forward));
    auto play=f.Step(*node,forward,leftward);
    ASSERT_TRUE(play); EXPECT_EQ(play->clip,11U);
    EXPECT_FALSE(f.Step(*node,leftward,leftward));
    EXPECT_FALSE(f.Step(*node,leftward,rightward));  // await confirmation without falling back to gait
    play=f.Step(*node,leftward,rightward);
    ASSERT_TRUE(play) << node->Explain();
    EXPECT_EQ(play->clip,13U);
    EXPECT_TRUE(play->poseSettle);
    EXPECT_FALSE(f.Step(*node,rightward,rightward));
}

TEST(PoseDriveAutoMovement, StarterDatabasesDefaultToOptionalAuthoredSupportMarkers) {
    auto schema=Api::MakeStarterSchema();
    ASSERT_TRUE(ValidatePoseSchema(schema).IsValid());
    for (const auto* marker : {"FootPlant_L","FootRelease_L","FootPlant_R","FootRelease_R"}) {
        const auto c=std::ranges::find(schema.channels,marker,&FeatureChannel::signal);
        ASSERT_NE(c,schema.channels.end());
        EXPECT_EQ(c->kind,ChannelKind::TimeToMarker);
        EXPECT_EQ(c->offsetsSeconds,std::vector<float>{0.F});
        EXPECT_GT(c->weight,0.F);
    }
    // Time to Marker does not require a marker to exist. An unmarked clip
    // is still indexable and its missing support remains unspecified.
    SKIP_WITHOUT_RUST();
    auto clip=MakeClip("legacy clip",2.F);
    schema.rootJoint=MoveSchema().rootJoint;
    std::erase_if(schema.channels,[](const FeatureChannel& c){return c.kind!=ChannelKind::TimeToMarker;});
    PoseDatabase index;
    ASSERT_TRUE(BuildPoseDatabase(schema,std::vector<BuildClip>{{clip.get(),true,0,{}}},
        BuildOptions{},index).IsOk());
    EXPECT_GT(index.SampleCount(),0U);
}

TEST(PoseDriveAutoMovement, StopEntryPrefersTheCurrentSupportFootFromIndexedMarkers) {
    SKIP_WITHOUT_RUST();
    for (const bool rightPlanted : {false,true}) {
        AutoMovementFixture f;
        const auto run=MakeClip("gait",2.F), wrong=MakeClip("wrong stop",2.F), match=MakeClip("matching stop",1.8F);
        const auto markers=[](bool right) {
            return std::vector<ClipMarker>{{right?"FootPlant_R":"FootPlant_L",.05},
                {right?"FootRelease_R":"FootRelease_L",.40},{right?"FootPlant_L":"FootPlant_R",.45},
                {right?"FootRelease_L":"FootRelease_R",.6}};
        };
        run->markers=markers(rightPlanted);
        match->markers=markers(rightPlanted);
        wrong->markers=markers(!rightPlanted);
        auto schema=MoveSchema();
        for (const auto* name : {"FootPlant_L","FootRelease_L","FootPlant_R","FootRelease_R"}) {
            FeatureChannel c;
            c.id="phase_"+std::to_string(schema.channels.size());c.signal=name;c.kind=ChannelKind::TimeToMarker;c.weight=.015F;
            c.horizon=std::string_view{name}.starts_with("FootPlant") ? 1.F : 1.3F;
            c.offsetsSeconds={0.F};schema.channels.push_back(c);
        }
        const auto db=std::make_shared<PoseDatabase>();
        ASSERT_TRUE(BuildPoseDatabase(schema,std::vector<BuildClip>{{run.get(),true,0,{}},
            {wrong.get(),false,0,{}},{match.get(),false,0,{}}},BuildOptions{},*db).IsOk());
        ASSERT_TRUE(f.library->Add("moves",db,std::vector<LibraryClip>{{"gait",10},
            {"wrong stop",11,{"motion.phase=5","motion.entry=.12..0.22"}},
            {"matching stop",12,{"motion.phase=5","motion.entry=.12..0.22"}}}).IsOk());
        f.input.deltaSeconds=f.sample.seconds=.02F;
        f.sample.forward={0,0,1};
        f.sample.right={1,0,0};
        f.sample.source=42;
        f.sample.grounded=true;
        f.input.supportsPoseSettle=true;
        const auto node=CreatePoseSearchNode({Text("database","moves"),
            Text("movement.input","Auto (Player Controller)"),NodeSetting{"motion.context",SettingKind::Bool,1.F,{}}},
            f.library,SearchSettings{});
        ASSERT_TRUE(node);
        const Math::Vector3 forward{0,0,2};
        const auto gait=f.Step(*node,forward,forward);
        ASSERT_TRUE(gait);EXPECT_EQ(gait->clip,10U);
        f.input.playingTimeSeconds=.18;
        const auto stop=f.Step(*node,forward,{});
        ASSERT_TRUE(stop) << node->Explain();
        EXPECT_EQ(stop->clip,12U);
        EXPECT_TRUE(stop->poseSettle);
        EXPECT_FALSE(stop->plantedSettle);
        EXPECT_GE(stop->timeSeconds,.119);
        EXPECT_LE(stop->timeSeconds,.221);
    }
}

TEST(PoseDriveAutoMovement, SameAngleReverseRejectsATakeApproachingFromTheOppositeDirection) {
    SKIP_WITHOUT_RUST();
    AutoMovementFixture f;
    const auto gait = MakeClip("gait",2.F);
    const auto right = MakeClip("forward to back",2.F);
    const auto wrong = MakeClip("back to forward",-2.F);
    for (const auto& clip : {right,wrong}) {
        auto middle = clip->bones.front().samples.front();
        middle.time=1.0;
        middle.pose.position.z=clip==right ? 2.F : -2.F;
        clip->bones.front().samples.insert(clip->bones.front().samples.begin()+1,middle);
        clip->bones.front().samples.back().pose.position.z=clip==right ? -2.F : 2.F;
    }
    const std::vector<BuildClip> clips{{gait.get(),true,0,{}},{wrong.get(),false,0,{}},
                                     {right.get(),false,0,{}}};
    const auto db=std::make_shared<PoseDatabase>();
    auto schema=MoveSchema();
    const auto path=TrajectorySchema().channels.front();
    schema.channels.push_back(path);
    ASSERT_TRUE(BuildPoseDatabase(schema,clips,BuildOptions{},*db).IsOk());
    ASSERT_TRUE(f.library->Add("moves",db,std::vector<LibraryClip>{
        {"gait",10},{"back to forward",11,{"motion.phase=6","motion.angle=-180..-150"}},
        {"forward to back",12,{"motion.phase=6","motion.angle=-180..-150"}}}).IsOk());
    f.input.deltaSeconds=f.sample.seconds=.02F;
    f.sample.source=42; f.sample.grounded=true;
    f.sample.forward={1,0,0}; f.sample.right={0,0,-1};
    auto node=CreatePoseSearchNode({Text("database","moves"),Text("movement.input","Auto (Player Controller)"),
        NodeSetting{"motion.context",SettingKind::Bool,1.F,{}},Number("searchInterval",1.F)},f.library,SearchSettings{});
    ASSERT_TRUE(node);
    const Math::Vector3 forward{2,0,0}, back{-2,0,0};
    auto play = f.Step(*node,forward,forward);
    ASSERT_TRUE(play);
    EXPECT_EQ(play->clip,10U);
    for (int i=0;i<4;++i) static_cast<void>(f.Step(*node,forward,forward));
    play=f.Step(*node,back,back);
    ASSERT_TRUE(play);
    EXPECT_EQ(play->clip,12U);
}

TEST(PoseDriveAutoMovement, ForwardReversalRejectsSidewaysApproachAtSameAngle) {
    SKIP_WITHOUT_RUST();
    AutoMovementFixture f;
    auto gait=MakeClip("forward gait",2.F), lateral=MakeClip("lateral reversal",0.F);
    auto middle=lateral->bones.front().samples.front();
    middle.time=1.0;
    middle.pose.position.x=2.F;
    lateral->bones.front().samples.insert(lateral->bones.front().samples.begin()+1,middle);
    lateral->bones.front().samples.back().pose.position.x=-2.F;
    const auto db=std::make_shared<PoseDatabase>();
    ASSERT_TRUE(BuildPoseDatabase(MoveSchema(),std::vector<BuildClip>{{gait.get(),true,0,{}},
        {lateral.get(),false,0,{}}},BuildOptions{},*db).IsOk());
    ASSERT_TRUE(f.library->Add("moves",db,std::vector<LibraryClip>{{"forward gait",10U},
        {"lateral reversal",11U,{"motion.phase=6","motion.angle=-180..-158"}}}).IsOk());
    f.input.deltaSeconds=f.sample.seconds=.02F;
    f.sample.source=42; f.sample.grounded=true;
    f.sample.forward={1,0,0};f.sample.right={0,0,1};
    auto n=CreatePoseSearchNode({Text("database","moves"),Text("movement.input","Auto (Player Controller)"),
        NodeSetting{"motion.context",SettingKind::Bool,1.F,{}},Number("searchInterval",1.F)},
        f.library,SearchSettings{});
    ASSERT_TRUE(n);
    const Math::Vector3 forward{2,0,0}, back{-2,0,0};
    auto play=f.Step(*n,forward,forward);
    ASSERT_TRUE(play); EXPECT_EQ(play->clip,10U);
    for(int i=0;i<4;++i) EXPECT_FALSE(f.Step(*n,forward,forward));
    play=f.Step(*n,forward,back);
    EXPECT_TRUE(!play || play->clip!=11U);
    EXPECT_NE(n->LastDecision().reason,PoseSearchReason::MovementTurn);
}

TEST(PoseDriveAutoMovement, SelectsStartAndStopWithoutGraphParametersAndFollowsDistance) {
    SKIP_WITHOUT_RUST();
    AutoMovementFixture f;
    ASSERT_TRUE(f.Build());
    auto node = CreatePoseSearchNode(f.Settings(),f.library,SearchSettings{});
    ASSERT_TRUE(node);
    const auto rest = f.Step(*node,{},{});
    ASSERT_TRUE(rest && rest->clip == 10);
    const auto start = f.Step(*node,{1,0,0},{5,0,0});
    ASSERT_TRUE(start && start->clip == 11 && !start->rateOnly);
    EXPECT_DOUBLE_EQ(start->timeSeconds,0);
    const auto rate = f.Step(*node,{2,0,0},{5,0,0});
    ASSERT_TRUE(rate && rate->rateOnly && rate->clip == 11);
    EXPECT_FLOAT_EQ(rate->speed,2.F);
    EXPECT_FALSE(node->Step(f.input)); // duplicate sample must not consume the same displacement again
    f.input.playingTimeSeconds = 1.0;
    const auto startRelease = f.Step(*node,{3,0,0},{5,0,0});
    ASSERT_TRUE(startRelease && startRelease->rateOnly && startRelease->speed == 1.F);
    const auto run = f.Step(*node,{4,0,0},{5,0,0});
    ASSERT_TRUE(run && run->clip == 10);
    const auto stop = f.Step(*node,{3,0,0},{},.6F);
    ASSERT_TRUE(stop && stop->clip == 12 && !stop->rateOnly);
    EXPECT_NEAR(stop->timeSeconds,.4,1.e-6);
    const auto slower = f.Step(*node,{1,0,0},{},.4F);
    ASSERT_TRUE(slower && slower->rateOnly && slower->speed > 0);
    const auto renewed = f.Step(*node,{1,0,0},{5,0,0});
    ASSERT_TRUE(renewed && renewed->rateOnly && renewed->speed == 1.F);
    const auto done = f.Step(*node,{2,0,0},{5,0,0});
    ASSERT_TRUE(done && done->clip == 10);
}

TEST(PoseDriveAutoMovement, UsesWorldSampleBasisForMirroredCutsAndRejectsBlockedOrStaleInput) {
    SKIP_WITHOUT_RUST();
    for (float sign : {-1.F,1.F}) {
        AutoMovementFixture f;
        ASSERT_TRUE(f.Build());
        auto node = CreatePoseSearchNode(f.Settings(),f.library,SearchSettings{});
        ASSERT_TRUE(node);
        ASSERT_TRUE(f.Step(*node,{3,0,0},{4,0,0}));
        f.sample.blocked = true;
        const auto blocked = f.Step(*node,{3,0,0},{0,0,sign*4});
        EXPECT_FALSE(blocked && (blocked->clip==13 || blocked->clip==14));
        f.sample.blocked = false;
        static_cast<void>(f.Step(*node,{3,0,0},{4,0,0}));
        const auto pivot = f.Step(*node,{3,0,0},{0,0,sign*4});
        ASSERT_TRUE(pivot);
        EXPECT_EQ(pivot->clip,sign>0?14U:13U);
        EXPECT_FALSE(pivot->rateOnly);
        f.input.playingTimeSeconds = .20;
        EXPECT_FALSE(f.Step(*node,{0,0,0},{0,0,sign*4}));
        f.input.controllerMotion.reset();
        const auto fallback = node->Step(f.input);
        ASSERT_TRUE(fallback && fallback->clip == 10);
        EXPECT_NE(node->Explain().find("waiting"),std::string::npos);
    }
}

TEST(PoseDriveAutoMovement, RejectsMissingCurveAndOverlongTimingButPreservesManualSettings) {
    SKIP_WITHOUT_RUST();
    AutoMovementFixture f;
    ASSERT_TRUE(f.Build());
    auto settings = f.Settings();
    auto curve = std::ranges::find(settings,std::string{"auto.startCurve"},&NodeSetting::name);
    ASSERT_NE(curve,settings.end());
    curve->text.clear();
    EXPECT_FALSE(CreatePoseSearchNode(settings,f.library,SearchSettings{}));
    curve->text = "0:0, 10:1";
    EXPECT_NE(ValidatePoseSearchSettings(settings,*f.library,SearchSettings{}).find("Movement Start"),std::string::npos);
    settings[1].text = "Manual";
    EXPECT_TRUE(CreatePoseSearchNode(settings,f.library,SearchSettings{}));
}

TEST(PoseDriveTurnProfiles, NonOverlappingAngleAndSpeedWindowsCoverBoundaries) {
    std::vector<MovementTurnProfile> profiles;
    ASSERT_TRUE(AppendTurnProfiles("15;60;.4;2;l;r;0;.45 | 60;120;.4;2;a;b;0;.43 | 120;180;.4;2;c;d;.19;.60","Walk",profiles));
    ASSERT_TRUE(AppendTurnProfiles("15;180;2;5;e;f;0;.60","Run",profiles));
    ASSERT_TRUE(AppendTurnProfiles("15;180;5;12;g;h;0;.62","Sprint",profiles));
    const auto get = [&](double angle,double speed) -> const MovementTurnProfile* {
        const auto match = std::ranges::find_if(profiles,[&](const auto& p) { return p.Covers(angle,speed); });
        return match == profiles.end() ? nullptr : &*match;
    };
    EXPECT_EQ(get(0,1),nullptr);
    ASSERT_TRUE(get(15,1)); EXPECT_EQ(get(15,1)->left,"l");
    ASSERT_TRUE(get(60,1)); EXPECT_EQ(get(60,1)->left,"a");
    ASSERT_TRUE(get(180,1)); EXPECT_EQ(get(180,1)->left,"c");
    ASSERT_TRUE(get(180,2)); EXPECT_EQ(get(180,2)->gait,"Run");
    ASSERT_TRUE(get(180,5)); EXPECT_EQ(get(180,5)->gait,"Sprint");
    EXPECT_FALSE(AppendTurnProfiles("45;100;1;3;l;r;0;.3","Overlap",profiles));
    EXPECT_FALSE(AppendTurnProfiles("91;181;1;3;l;r;0;.3","Outside",profiles));
    EXPECT_FALSE(AppendTurnProfiles("35;50;50;60;l;r;.2;.3","SidePlant",profiles));
    EXPECT_TRUE(TurnUsesRight(45,8,false));
    EXPECT_FALSE(TurnUsesRight(-45,8,true));
    EXPECT_FALSE(TurnUsesRight(179.99,8,false));
    EXPECT_FALSE(TurnUsesRight(-179.99,8,false));
    EXPECT_TRUE(TurnUsesRight(-180,8,true));
}

TEST(PoseDriveTurnProfiles, MatchesAllThreeApproachSpeedsAndPreservesTheSideAtTheRearSeam) {
    SKIP_WITHOUT_RUST();
    for (const auto& [speed,gait,expected] : std::vector<std::tuple<float,const char*,std::uint64_t>>{
            {1,"Walk",13},{3,"Run",14},{6,"Sprint",11}}) {
        for (const float sideNoise : {-0.001F,0.001F}) {
            AutoMovementFixture f;
            ASSERT_TRUE(f.Build());
            const std::vector<NodeSetting> cfg{Text("database","moves"),Text("movement.input","Auto (Player Controller)"),
                Text("turn.walk","120;180;.5;2;left;right;.14;.55"),
                Text("turn.run","120;180;2;5;right;left;.14;.55"),
                Text("turn.sprint","120;180;5;10;start;stop;.14;.6"),
                Text("turn.rearSide","Left")};
            auto node = CreatePoseSearchNode(cfg,f.library,SearchSettings{});
            ASSERT_TRUE(node);
            const auto ordinary = f.Step(*node,{speed,0,0},{speed,0,0});
            ASSERT_TRUE(ordinary && ordinary->clip == 10);
            const auto reverse = f.Step(*node,{speed*.55F,0,0},{-speed,0,sideNoise});
            ASSERT_TRUE(reverse);
            EXPECT_EQ(reverse->clip,expected);
            EXPECT_EQ(reverse->timeSeconds,0);
            EXPECT_EQ(reverse->speed,0);
            EXPECT_NE(node->LastDecision().message.find(gait),std::string::npos);
            EXPECT_EQ(node->LastDecision().reason,PoseSearchReason::MovementTurn);

            f.input.playingTimeSeconds = .02;
            const auto brake = f.Step(*node,{speed*.3F,0,0},{-speed,0,-sideNoise});
            ASSERT_TRUE(brake && brake->rateOnly);
            EXPECT_EQ(brake->clip,expected);
            EXPECT_GT(brake->speed,0);
            const auto reached = f.Step(*node,{-speed,0,0},{-speed,0,0});
            ASSERT_TRUE(reached && reached->rateOnly);
            EXPECT_EQ(reached->clip,expected);
            f.input.playingTimeSeconds = .14;
            const auto push = f.Step(*node,{-speed,0,0},{-speed,0,0});
            ASSERT_TRUE(push && push->rateOnly);
            EXPECT_FLOAT_EQ(push->speed,1.F);
            f.input.playingTimeSeconds = .61;
            const auto resumed = f.Step(*node,{-speed,0,0},{-speed,0,0});
            ASSERT_TRUE(resumed && !resumed->rateOnly && resumed->clip == 10);
        }
    }
}

TEST(PoseDriveTurnProfiles, ReleaseDuringHeldTurnStartsBrakeOnTheSameTick) {
    SKIP_WITHOUT_RUST();
    for (const bool brakeAvailable : {true,false}) {
        AutoMovementFixture f;
        ASSERT_TRUE(f.Build());
        auto settings = f.Settings();
        settings.push_back(Text("turn.run","120;180;2;5;left;right;.14;.55"));
        auto node = CreatePoseSearchNode(settings,f.library,SearchSettings{});
        ASSERT_TRUE(node);
        ASSERT_TRUE(f.Step(*node,{3,0,0},{3,0,0}));
        const auto reverse = f.Step(*node,{1.5F,0,0},{-3,0,0});
        ASSERT_TRUE(reverse && reverse->clip == 13U && reverse->speed == 0.F);
        f.input.playingTimeSeconds = .02;
        const auto stop = f.Step(*node,{1,0,0},{},brakeAvailable ? .75F : 1.5F);
        ASSERT_TRUE(stop);
        if (brakeAvailable) {
            EXPECT_EQ(stop->clip,12U);
            EXPECT_FALSE(stop->rateOnly);
            EXPECT_NEAR(stop->timeSeconds,.25,1e-6);
        } else {
            EXPECT_EQ(stop->clip,13U);
            EXPECT_TRUE(stop->rateOnly);
            EXPECT_FLOAT_EQ(stop->speed,1.F);
            const auto later = f.Step(*node,{.7F,0,0},{},.75F);
            ASSERT_TRUE(later && later->clip == 12U && !later->rateOnly);
        }
    }
}

TEST(PoseDriveTurnProfiles, SettleUsesOnlyTheSupportPhaseAlreadyReached) {
    SKIP_WITHOUT_RUST();
    for (const bool sdk : {false,true}) {
        for (const double at : {.06,.20}) {
            AutoMovementFixture f;
            ASSERT_TRUE(f.Build());
            f.input.supportsPoseSettle = sdk;
            auto settings = f.Settings();
            settings.push_back(Text("turn.run","120;180;2;5;left;right;.14;.55"));
            settings.push_back(Number("turn.settle",.32F));
            auto node = CreatePoseSearchNode(settings,f.library,SearchSettings{});
            ASSERT_TRUE(node);
            ASSERT_TRUE(f.Step(*node,{3,0,0},{3,0,0}));
            ASSERT_TRUE(f.Step(*node,{1.5F,0,0},{-3,0,0}));
            f.input.playingTimeSeconds = at;
            if (at >= .14) {
                const auto resume = f.Step(*node,{-1.5F,0,0},{-3,0,0});
                ASSERT_TRUE(resume && resume->rateOnly);
            }
            const auto stop = f.Step(*node,{1,0,0},{},.75F);
            ASSERT_TRUE(stop && stop->clip == 12U && !stop->rateOnly);
            EXPECT_EQ(stop->poseSettle,sdk);
            EXPECT_EQ(stop->plantedSettle,sdk && at >= .14);
            EXPECT_FLOAT_EQ(stop->fadeSeconds,sdk ? .32F : .2F);
            EXPECT_NEAR(stop->timeSeconds,.25,1e-6);
        }
    }
}

TEST(PoseDriveTurnProfiles, NeutralTickBetweenOppositeKeysDoesNotEatTheTurn) {
    SKIP_WITHOUT_RUST();
    AutoMovementFixture f;
    ASSERT_TRUE(f.Build());
    auto cfg = f.Settings();
    cfg.push_back(Text("turn.run","120;180;1.8;5;left;right;.14;.55"));
    auto node = CreatePoseSearchNode(cfg,f.library,SearchSettings{});
    ASSERT_TRUE(node);
    ASSERT_TRUE(f.Step(*node,{3,0,0},{3,0,0}));
    const auto neutral = f.Step(*node,{1.5F,0,0},{},.75F);
    ASSERT_TRUE(neutral && neutral->clip == 12U);
    f.input.playing = false; // host hasn't yet raised playing for the newly selected brake
    const auto reverse = f.Step(*node,{.9F,0,0},{-3,0,0});
    ASSERT_TRUE(reverse && reverse->clip == 13U && !reverse->rateOnly);
    EXPECT_EQ(node->LastDecision().reason,PoseSearchReason::MovementTurn);
}

TEST(PoseDriveTurnProfiles, StraightAndSmallMotionUseNormalSearchAndSideCutNeedsNoClockHold) {
    SKIP_WITHOUT_RUST();
    AutoMovementFixture f;
    ASSERT_TRUE(f.Build());
    auto settings = f.Settings();
    settings.push_back(Text("turn.run","40;120;1;8;left;right;0;.42"));
    auto node = CreatePoseSearchNode(settings,f.library,SearchSettings{});
    ASSERT_TRUE(node);
    ASSERT_TRUE(f.Step(*node,{3,0,0},{3,0,0}));
    const auto straight = f.Step(*node,{3,0,0},{3,0,.01F});
    EXPECT_FALSE(straight && straight->clip != 10);
    const auto slight = f.Step(*node,{3,0,0},{3,0,.9F});
    EXPECT_FALSE(slight && slight->clip != 10);
    const auto cut = f.Step(*node,{2,0,1},{0,0,3});
    ASSERT_TRUE(cut);
    EXPECT_EQ(cut->clip,14U);
    EXPECT_FLOAT_EQ(cut->speed,1.F);
    f.sample.blocked = true;
    const auto blocked = f.Step(*node,{0,0,0},{0,0,3});
    ASSERT_TRUE(blocked && blocked->clip==10);
}

TEST(PoseDriveTurnProfiles, TravelCurvesAreOptionalPerSideAndMustEndAtRelease) {
    std::vector<MovementTurnProfile> p;
    ASSERT_TRUE(AppendTurnProfiles("40;120;1;8;l;r;0;.42;-;0:0,.21:.5,.42:1","Run",p));
    ASSERT_FALSE(p.front().leftTravel);
    ASSERT_TRUE(p.front().rightTravel);
    EXPECT_NEAR(p.front().rightTravel->SecondsAt(.75),.315,1.e-7);
    for (const char* bad : {"40;120;1;8;l;r;0;.42;-;0:0,.43:1",
                            "40;120;1;8;l;r;0;.42;-;0:0,.1:.5,.42:.4",
                            "90;180;1;8;l;r;.1;.42;-;0:0,.42:1",
                            "40;120;1;8;l;r;0;.42;-",
                            "40;120;1;8;l;r;0;.42;-;-"}) {
        p.clear();
        EXPECT_FALSE(AppendTurnProfiles(bad,"Run",p)) << bad;
    }
}

TEST(PoseDriveTurnProfiles, RunningCutTracksAchievedTravelWithoutSeekingOrChangingOldHosts) {
    SKIP_WITHOUT_RUST();
    for (const bool rateOnly : {false,true}) {
        AutoMovementFixture f;
        ASSERT_TRUE(f.Build());
        f.input.supportsRateOnly = rateOnly;
        auto settings = f.Settings();
        settings.push_back(Text("turn.run","40;120;1;8;left;right;0;.42;-;0:0,.2:.4,.42:1"));
        auto node = CreatePoseSearchNode(settings,f.library,SearchSettings{});
        ASSERT_TRUE(node);
        ASSERT_TRUE(f.Step(*node,{3,0,0},{3,0,0}));
        const auto cut = f.Step(*node,{2,0,1},{0,0,3});
        ASSERT_TRUE(cut && cut->clip == 14 && !cut->rateOnly);
        EXPECT_FLOAT_EQ(cut->speed,rateOnly ? 0.F : 1.F);
        // A runtime clone retains the active turn even after its source is destroyed.
        node = node->Clone();
        const auto next = f.Step(*node,{0,0,1},{0,0,3});
        if (!rateOnly) {
            EXPECT_FALSE(next);
            continue;
        }
        ASSERT_TRUE(next && next->clip == 14 && next->rateOnly);
        EXPECT_NEAR(next->speed,.5F,1.e-5F);
        EXPECT_FALSE(node->Step(f.input)); // repeated sequence is not new distance
        f.input.playingTimeSeconds = .01;
        const auto noTravel = f.Step(*node,{0,0,0},{0,0,3});
        ASSERT_TRUE(noTravel && noTravel->rateOnly);
        EXPECT_FLOAT_EQ(noTravel->speed,0.F);
        f.sample.blocked = true;
        const auto blocked = f.Step(*node,{0,0,0},{0,0,3});
        ASSERT_TRUE(blocked && blocked->rateOnly);
        EXPECT_FLOAT_EQ(blocked->speed,1.F);
    }
}

namespace {
class AuthoringTravelClip final : public PoseClip {
public:
    bool stationary = false;
    const std::string& Id() const noexcept override { return id; }
    double Duration() const noexcept override { return 4.; }
    bool Skeletal() const noexcept override { return true; }
    bool Conformed() const noexcept override { return false; }
    const std::vector<ClipBone>& Bones() const noexcept override { return bones; }
    bool SampleLocal(double t, bool, std::vector<LocalTransform>& out) const override {
        out.resize(2);
        // Child has no motion of its own; it inherits the real travelling root.
        out[0] = bones[0].rest;
        out[1] = bones[1].rest;
        out[0].position = {0.F, float(t), stationary ? 0.F : float(t*t)};
        return true;
    }
private:
    std::string id{"source"};
    std::vector<ClipBone> bones{{"root",-1,{}},{"hips",0,{}}};
};
} // namespace

TEST(PoseDriveTurnAuthoring, SamplesParentWorldMotionAndCompressesTheExactCrop) {
    const AuthoringTravelClip clip;
    const auto curve = AuthorTurnTravel(clip,"hips","Y",.5,1.,120.);
    ASSERT_TRUE(curve.error.empty()) << curve.error;
    EXPECT_LT(curve.keys,64U);
    EXPECT_NEAR(curve.metres,2.,1.e-5);
    const auto parsed=StartDistanceProfile::Parse(curve.text);
    ASSERT_TRUE(parsed);
    EXPECT_DOUBLE_EQ(parsed->EndSeconds(),1.);
    EXPECT_NEAR(parsed->SecondsAt(.75),.5,1./240.);
}

TEST(PoseDriveTurnAuthoring, RefusesStationaryBadJointOrMismatchedCrop) {
    AuthoringTravelClip clip;
    EXPECT_FALSE(AuthorTurnTravel(clip,"absent","Y",0.,1.,60.).error.empty());
    EXPECT_FALSE(AuthorTurnTravel(clip,"hips","Y",3.5,1.,60.).error.empty());
    clip.stationary=true;
    EXPECT_FALSE(AuthorTurnTravel(clip,"root","Y",0.,1.,60.).error.empty());
    const auto zUp=AuthorTurnTravel(clip,"root","Z",0.,1.,60.);
    ASSERT_TRUE(zUp.error.empty()) << zUp.error;
    EXPECT_NEAR(zUp.metres,1.,1.e-5);
}

TEST(PoseDriveTurnAuthoring, KeepsUnrelatedRowsAndRequiresExplicitExactReplacement) {
    const std::string old="30;65;1;5;l;r;0;.72";
    const std::string next90="65;115;1;5;ll;rr;0;.78;-;0:0,.78:1";
    const std::string new45="30;65;1;5;l;r;0;.72;0:0,.72:1;-";
    std::string merged;
    EXPECT_TRUE(CombineAuthoredTurnRow(old,next90,false,merged).empty());
    EXPECT_EQ(merged,old+"|"+next90);
    const std::string existing=merged;
    EXPECT_FALSE(CombineAuthoredTurnRow(existing,new45,false,merged).empty());
    const std::string original=old+"|"+next90;
    EXPECT_TRUE(CombineAuthoredTurnRow(original,new45,true,merged).empty());
    EXPECT_EQ(merged,next90+"|"+new45);
    EXPECT_FALSE(CombineAuthoredTurnRow(original,"45;65;1;5;l;r;0;.72",true,merged).empty());
}

TEST(PoseDriveTurnPresets, DatabaseSaveUndoReopenAndLegacyPayload) {
    PoseDatabaseFile legacy;
    legacy.databaseId="moves";
    std::string disk=SerializePoseDatabaseFile(legacy);
    EXPECT_EQ(disk.find("turnProfiles"),std::string::npos);
    PoseDatabaseFile old;
    ASSERT_TRUE(ParsePoseDatabaseFile(disk,old));
    EXPECT_TRUE(old.turnPresets.empty());

    DocumentIo io;
    io.read=[&](const std::string&,std::uint32_t) -> std::optional<std::string> { return disk; };
    io.write=[&](const std::string&,std::uint32_t,const std::string& payload) { disk=payload;return true; };
    PoseDatabaseDocument editor(io);
    ASSERT_TRUE(editor.Open("moves.asset").IsOk());
    TurnPreset p;
    p.id="Responsive Run";
    p.rows[1]="40;120;1;8;left;right;0;.42;-;0:0,.42:1";
    p.rate=1.8;
    ASSERT_TRUE(editor.SetTurnPreset(p));
    ASSERT_TRUE(editor.Undo());
    EXPECT_TRUE(editor.TurnPresets().empty());
    ASSERT_TRUE(editor.Redo());
    ASSERT_TRUE(editor.Save().IsOk()) << editor.SchemaProblem();
    PoseDatabaseDocument reopened(io);
    ASSERT_TRUE(reopened.Open("moves.asset").IsOk());
    ASSERT_EQ(reopened.TurnPresets(),std::vector<TurnPreset>{p});
    p.rows[0]="40;120;1;8;left;right;0;.42";
    EXPECT_FALSE(reopened.SetTurnPreset(p)) << "overlapping gait ranges leave the named profile untouched";
    EXPECT_FALSE(reopened.IsDirty());
}

TEST(PoseDriveTurnPresets, NamedProfileDrivesCutAndHotRemovalDoesNotFreezeLocomotion) {
    SKIP_WITHOUT_RUST();
    AutoMovementFixture f;
    ASSERT_TRUE(f.Build());
    const auto db=f.library->Find("moves")->database;
    const std::vector<LibraryClip> clips{{"locomotion",10},{"start",11},{"stop",12},{"left",13},{"right",14}};
    TurnPreset p;
    p.id="Responsive Run";
    p.rows[1]="40;120;1;8;left;right;0;.42;-;0:0,.42:.84";
    p.rate=1.4;
    ASSERT_TRUE(f.library->Replace("moves",db,clips,{},std::span(&p,1)).IsOk());
    auto settings=f.Settings();
    settings.push_back(Text("turn.run","stale legacy text is ignored while a named profile is selected"));
    settings.push_back(Text("turn.preset",p.id));
    ASSERT_EQ(ValidatePoseSearchSettings(settings,*f.library,SearchSettings{}),"");
    auto node=CreatePoseSearchNode(settings,f.library,SearchSettings{});
    ASSERT_TRUE(node);
    ASSERT_TRUE(f.Step(*node,{3,0,0},{3,0,0}));
    const auto cut=f.Step(*node,{2,0,1},{0,0,3});
    ASSERT_TRUE(cut && cut->clip==14 && !cut->rateOnly);
    const auto sync=f.Step(*node,{0,0,4},{0,0,4});
    ASSERT_TRUE(sync && sync->rateOnly);
    EXPECT_NEAR(sync->speed,1.4,1.e-5);
    ASSERT_TRUE(f.library->Replace("moves",db,clips).IsOk());
    const auto restore=f.Step(*node,{0,0,4},{0,0,4});
    ASSERT_TRUE(restore && restore->rateOnly);
    EXPECT_FLOAT_EQ(restore->speed,1.F);
    const auto resume=f.Step(*node,{0,0,4},{0,0,4});
    ASSERT_TRUE(resume && resume->clip==10);
    EXPECT_NE(node->Explain().find("missing"),std::string::npos);
    EXPECT_NE(ValidatePoseSearchSettings(settings,*f.library,SearchSettings{}).find("missing"),std::string::npos);
}


TEST(PoseDriveMovementTurnTest, RejectsOverlapsAndMakesRearSideStable) {
    EXPECT_FALSE(ExplicitTurn::MovementTurnInputs::Parse("actual; actual; on_ground; 22; 8; Left; 4"));
    EXPECT_FALSE(ExplicitTurn::MovementTurnInputs::Parse("actual; desired; on_ground; 22; 8; Rear; 4"));
    const auto setup = ExplicitTurn::MovementTurnInputs::Parse("actual; desired; on_ground; 22; 8; Left; 4");
    ASSERT_TRUE(setup);
    std::vector<ExplicitTurn::MovementTurnProfile> profiles;
    EXPECT_TRUE(ExplicitTurn::AppendTurnProfiles("35; 115; 1; 4; cutL; cutR; 0; .4 | 115; 180; 1; 4; rearL; rearR; .2; .6","Run",profiles));
    ASSERT_EQ(profiles.size(),2U);
    EXPECT_FALSE(profiles[0].Covers(115.,2.));
    EXPECT_TRUE(profiles[1].Covers(115.,2.));
    EXPECT_TRUE(profiles[1].Covers(180.,2.));
    EXPECT_FALSE(profiles[1].Covers(180.,4.));
    EXPECT_FALSE(ExplicitTurn::AppendTurnProfiles("90; 100; 2; 4; otherL; otherR; 0; .5","Sprint",profiles));
    EXPECT_FALSE(ExplicitTurn::TurnUsesRight(179.99,setup->rearSeam,setup->preferRight));
    EXPECT_FALSE(ExplicitTurn::TurnUsesRight(-179.99,setup->rearSeam,setup->preferRight));
    EXPECT_TRUE(ExplicitTurn::TurnUsesRight(90.,setup->rearSeam,setup->preferRight));
}

class PoseDriveMovementTurnPlaybackTest : public ::testing::Test {
protected:
    std::shared_ptr<PoseDatabaseLibrary> MakeLibrary() {
        auto run = MakeClip("run",2.F);
        auto cutL = MakeClip("cutL",1.F);
        auto cutR = MakeClip("cutR",1.F);
        auto rearL = MakeClip("rearL",1.F);
        auto rearR = MakeClip("rearR",1.F);
        const auto db = std::make_shared<PoseDatabase>();
        const std::vector<BuildClip> assets{{run.get(),true,0,{},false,{}},{cutL.get(),false,0,{},false,{}},
            {cutR.get(),false,0,{},false,{}},{rearL.get(),false,0,{},false,{}},{rearR.get(),false,0,{},false,{}}};
        if (!BuildPoseDatabase(MoveSchema(),assets,BuildOptions{},*db).IsOk()) return {};
        const auto library = std::make_shared<PoseDatabaseLibrary>();
        return library->Add("moves",db,std::vector<LibraryClip>{{"run",10U,{}},{"cutL",11U,{}},{"cutR",12U,{}},
            {"rearL",13U,{}},{"rearR",14U,{}}}).IsOk() ? library : nullptr;
    }
    std::vector<NodeSetting> Settings(bool includeInput=true) {
        auto settings = Standard();
        const std::string prefix = includeInput ? "profiles; actual; wanted; on_ground; 25; 8; Left; 4" : "profiles; missing";
        settings.push_back(Text("pivot.motion",prefix +
            " | Run; 35; 115; 1; 4; cutL; cutR; 0; .42 | Run; 115; 180; 1; 4; rearL; rearR; .20; .60"));
        return settings;
    }
    StepInput Input(bool rateOnly=true) {
        StepInput in;
        in.deltaSeconds=.1F;
        in.supportsRateOnly=rateOnly;
        in.vectorParameter = [this](const std::string& name,Math::Vector3& out) {
            if (name=="actual") out=actual;
            else if (name=="wanted") out=desired;
            else return false;
            return true;
        };
        in.numberParameter = [this](const std::string& name,double& out) {
            if (name!="on_ground") return false;
            out=grounded;
            return true;
        };
        return in;
    }
    Math::Vector3 actual{0,0,2},desired{0,0,2};
    double grounded=1;
};

TEST_F(PoseDriveMovementTurnPlaybackTest, OwnsBrakingRateAndReleasesWithoutSeekingOnInterruption) {
    SKIP_WITHOUT_RUST();
    auto library = MakeLibrary();
    ASSERT_TRUE(library);
    auto node = CreatePoseSearchNode(Settings(),library,SearchSettings{});
    ASSERT_TRUE(node);
    auto in = Input();
    auto result = node->Step(in);
    ASSERT_TRUE(result);
    EXPECT_EQ(result->clip,10U);
    in.playing=true; in.playingClip=10U; in.playingTimeSeconds=.1;
    desired={.001F,0,-2.F};
    result=node->Step(in);
    ASSERT_TRUE(result);
    EXPECT_EQ(result->clip,13U);
    EXPECT_EQ(result->speed,0.F);
    EXPECT_FALSE(result->rateOnly);
    EXPECT_EQ(node->LastDecision().reason,PoseSearchReason::MovementTurn);
    in.playingClip=13U; in.playingTimeSeconds=0.;
    actual={0,0,1.2F};
    desired={-.001F,0,-2.F};
    result=node->Step(in);
    ASSERT_TRUE(result);
    EXPECT_EQ(result->clip,13U);
    EXPECT_TRUE(result->rateOnly);
    EXPECT_NEAR(result->speed,.8,1e-6);
    in.playingTimeSeconds=.08;
    in.deltaSeconds=0.0F;
    EXPECT_FALSE(node->Step(in)) << "a paused pose must not relinquish the turn's rate clock";
    in.deltaSeconds=.1F;
    desired={0,0,2};
    result=node->Step(in);
    ASSERT_TRUE(result);
    EXPECT_TRUE(result->rateOnly);
    EXPECT_EQ(result->clip,13U);
    EXPECT_EQ(result->speed,1.F);
    EXPECT_EQ(result->timeSeconds,0.);
    result=node->Step(in);
    ASSERT_TRUE(result);
    EXPECT_EQ(result->clip,10U);
    EXPECT_FALSE(result->rateOnly);
}

TEST_F(PoseDriveMovementTurnPlaybackTest, OlderHostPlaysNormallyAndOrdinaryCutFallsBackOnAirborneFrame) {
    SKIP_WITHOUT_RUST();
    auto library=MakeLibrary();
    ASSERT_TRUE(library);
    auto node=CreatePoseSearchNode(Settings(),library,SearchSettings{});
    ASSERT_TRUE(node);
    auto in=Input(false);
    auto result=node->Step(in);
    ASSERT_TRUE(result);
    EXPECT_EQ(result->clip,10U);
    in.playing=true; in.playingClip=10U; in.playingTimeSeconds=.1;
    desired={0,0,-2};
    result=node->Step(in);
    ASSERT_TRUE(result);
    EXPECT_EQ(result->clip,13U);
    EXPECT_EQ(result->speed,1.F);
    EXPECT_FALSE(result->rateOnly);
    in.playingClip=13U; in.playingTimeSeconds=.1;
    EXPECT_FALSE(node->Step(in));
    grounded=0;
    result=node->Step(in);
    ASSERT_TRUE(result);
    EXPECT_EQ(result->clip,10U);
    in.playingClip=10U; in.playingTimeSeconds=.1;
    grounded=1; desired={2,0,0};
    result=node->Step(in);
    ASSERT_TRUE(result);
    EXPECT_EQ(result->clip,12U);
}

TEST_F(PoseDriveMovementTurnPlaybackTest, RejectsUnboundProfilesAndReusedStartOrStopClips) {
    SKIP_WITHOUT_RUST();
    auto library=MakeLibrary();
    ASSERT_TRUE(library);
    EXPECT_FALSE(CreatePoseSearchNode(Settings(false),library,SearchSettings{}));
    auto settings=Settings();
    settings.push_back(Text("start.distance","rearL; travelled; 4; 0:0, .5:2"));
    EXPECT_FALSE(CreatePoseSearchNode(settings,library,SearchSettings{}));
    settings=Settings();
    settings.push_back(Text("stop.entry","rearR; remaining; 0:2, .5:0"));
    EXPECT_FALSE(CreatePoseSearchNode(settings,library,SearchSettings{}));
}


TEST(PoseDriveMovementPivotTest, DoesNotSelectAPivotWhenItsWorldRequirementIsUnknownOrInvalid) {
    SKIP_WITHOUT_RUST();
    auto run = MakeClip("run", 2.F);
    auto left = MakeClip("left", 1.F);
    auto right = MakeClip("right", 1.F);
    const auto db = std::make_shared<PoseDatabase>();
    const std::vector<BuildClip> assets{{run.get(), true, 0, {}},{left.get(),false,0,{}},{right.get(),false,0,{}}};
    ASSERT_TRUE(BuildPoseDatabase(MoveSchema(),assets,BuildOptions{},*db).IsOk());
    auto library = std::make_shared<PoseDatabaseLibrary>();
    ASSERT_TRUE(library->Add("moves",db,std::vector<LibraryClip>{
        {"run",10U},{"left",11U},{"right",12U,{"env.wallDistance=.1..1.0"}}
    }).IsOk());
    auto settings = Standard();
    settings.push_back(Text("probe.position","me"));
    settings.push_back(Text("probe.heading","yaw"));
    settings.push_back(Text("pivot.motion","actual; wanted; grounded; left; right; .42; .8; 60; 35; 120"));
    auto node = CreatePoseSearchNode(settings,library,SearchSettings{});
    ASSERT_TRUE(node);
    StepInput in;
    in.deltaSeconds=.1F;
    in.vectorParameter = [](const std::string& name, Math::Vector3& out) {
        out = name=="me" ? Math::Vector3{} :
            name=="wanted" ? Math::Vector3{2,0,0} : Math::Vector3{0,0,2};
        return true;
    };
    in.numberParameter = [](const std::string& name,double& out) {
        out = name=="grounded" ? 1.0 : 0.0;
        return name=="grounded" || name=="yaw"; // never a synthetic env read
    };
    auto result=node->Step(in);
    ASSERT_TRUE(result);
    EXPECT_EQ(result->clip,10U);
    in.playing=true;
    in.playingClip=10U;
    in.playingTimeSeconds=.1;
    EXPECT_FALSE(node->Step(in)); // no cast: no valid world value
    Testing::FakeWorld world;
    world.Add({-50,-1,-50},{50,0,50});
    in.raycast=[&](const Math::Vector3& origin,const Math::Vector3& direction,float range,std::uint32_t,
                   ProbeHit& hit) { return world.Cast(origin,direction,range,hit); };
    EXPECT_FALSE(node->Step(in)); // flat ground; wall farther than requirement
    world.Add({-2,0,.6F},{2,1,1});
    result=node->Step(in);
    ASSERT_TRUE(result);
    EXPECT_EQ(result->clip,12U);
}

TEST(PoseDriveMovementPivotTest, StopDistanceEntryAndMovingPivotUseSeparateTakes) {
    SKIP_WITHOUT_RUST();
    auto run = MakeClip("run", 2.F);
    auto stop = MakeClip("stop", .5F);
    auto left = MakeClip("left", 1.F);
    auto right = MakeClip("right", 1.F);
    const auto db = std::make_shared<PoseDatabase>();
    const std::vector<BuildClip> assets{
        {run.get(),true,0,{}},{stop.get(),false,0,{}},{left.get(),false,0,{}},{right.get(),false,0,{}}};
    ASSERT_TRUE(BuildPoseDatabase(MoveSchema(),assets,BuildOptions{},*db).IsOk());
    auto library=std::make_shared<PoseDatabaseLibrary>();
    ASSERT_TRUE(library->Add("moves",db,std::vector<LibraryClip>{
        {"run",10U},{"stop",13U},{"left",11U},{"right",12U}
    }).IsOk());
    auto settings=Standard();
    settings.push_back(Text("pivot.motion","actual; wanted; grounded; left; right; .42; .8; 60; 35; 120"));
    settings.push_back(Text("stop.entry","stop; metres; 0:1.8, .5:.6, 1:0"));
    auto node=CreatePoseSearchNode(settings,library,SearchSettings{});
    ASSERT_TRUE(node);
    const auto conflict=Text("stop.entry","right; metres; 0:1.8, .5:.6, 1:0");
    settings.back()=conflict;
    EXPECT_FALSE(CreatePoseSearchNode(settings,library,SearchSettings{}));
    StepInput in;
    in.deltaSeconds=.1F;
    Math::Vector3 wanted{2,0,0};
    float speed=2.F;
    in.vectorParameter = [&](const std::string& name,Math::Vector3& out) {
        out=name=="wanted" ? wanted : name=="actual" ? Math::Vector3{0,0,2.F} : Math::Vector3{0,0,speed};
        return true;
    };
    in.numberParameter = [](const std::string& name,double& out) {
        out=name=="metres" ? .6 : 1.;
        return name=="metres" || name=="grounded";
    };
    auto result=node->Step(in);
    ASSERT_TRUE(result);
    EXPECT_EQ(result->clip,10U);
    in.playing=true;
    in.playingClip=10U;
    in.playingTimeSeconds=.1;
    result=node->Step(in);
    ASSERT_TRUE(result);
    EXPECT_EQ(result->clip,12U);
    EXPECT_DOUBLE_EQ(result->timeSeconds,0.0);
    in.playingClip=12U;
    in.playingTimeSeconds=.3;
    EXPECT_FALSE(node->Step(in));
    // The request ends during the cut. Ordinary selection may then choose a
    // stop and only that clip's clock gets a distance-matched entry.
    wanted={};
    speed=.5F;
    result=node->Step(in);
    ASSERT_TRUE(result);
    EXPECT_EQ(result->clip,13U);
    EXPECT_DOUBLE_EQ(result->timeSeconds,.5);
}

// The library ---------------------------------------------------------------------------------------------------

TEST(PoseDriveLibraryTest, AddsFindsAndRemoves) {
    SKIP_WITHOUT_RUST();
    Fixture fixture;
    ASSERT_TRUE(fixture.Build());
    PoseDatabaseLibrary library;
    ASSERT_TRUE(library.Add("moves", fixture.database, fixture.bindings).IsOk());
    EXPECT_EQ(library.Count(), 1U);
    EXPECT_EQ(library.Ids(), (std::vector<std::string>{"moves"}));
    EXPECT_EQ(library.Add("moves", fixture.database, fixture.bindings).code, LibraryCode::DuplicateId);
    EXPECT_EQ(library.Add("", fixture.database, fixture.bindings).code, LibraryCode::EmptyId);
    const auto entry = library.Find("moves");
    ASSERT_NE(entry, nullptr);
    EXPECT_EQ(entry->ClipOf(kFastGuid), 1);
    EXPECT_EQ(entry->ClipOf(99U), -1);
    EXPECT_TRUE(library.Remove("moves"));
    EXPECT_FALSE(library.Remove("moves"));
    EXPECT_EQ(library.Find("moves"), nullptr);
    EXPECT_NE(entry->database, nullptr) << "a node that found the entry keeps it alive";
}

TEST(PoseDriveLibraryTest, RefusesBindingsThatDoNotFitTheDatabase) {
    SKIP_WITHOUT_RUST();
    Fixture fixture;
    ASSERT_TRUE(fixture.Build());
    PoseDatabaseLibrary library;
    EXPECT_EQ(library.Add("a", fixture.database, std::span<const LibraryClip>(fixture.bindings).first(1U)).code,
              LibraryCode::UnboundClip);
    std::vector<LibraryClip> unknown = fixture.bindings;
    unknown[0].clipId = "nope";
    EXPECT_EQ(library.Add("a", fixture.database, unknown).code, LibraryCode::UnknownClip);
    std::vector<LibraryClip> shared = fixture.bindings;
    shared[1].guid = shared[0].guid;
    EXPECT_EQ(library.Add("a", fixture.database, shared).code, LibraryCode::DuplicateGuid);
    EXPECT_EQ(library.Add("a", nullptr, fixture.bindings).code, LibraryCode::NotLoaded);
    EXPECT_EQ(library.Count(), 0U);
}

TEST(PoseDriveLibraryTest, FindsTheRowNearestATime) {
    SKIP_WITHOUT_RUST();
    Fixture fixture;
    ASSERT_TRUE(fixture.Build());
    PoseDatabaseLibrary library;
    ASSERT_TRUE(library.Add("moves", fixture.database, fixture.bindings).IsOk());
    const auto entry = library.Find("moves");
    ASSERT_NE(entry, nullptr);
    const std::int64_t row = entry->NearestRow(1U, 1.0);
    ASSERT_GE(row, 0);
    EXPECT_EQ(fixture.database->Sample(static_cast<std::uint32_t>(row)).clip, 1U);
    EXPECT_NEAR(fixture.database->Sample(static_cast<std::uint32_t>(row)).time, 1.0F, 0.02F);
    EXPECT_EQ(entry->NearestRow(1U, -5.0), static_cast<std::int64_t>(entry->clipFirstRow[1]));
    EXPECT_EQ(entry->NearestRow(1U, 99.0), static_cast<std::int64_t>(entry->clipEndRow[1]) - 1);
    EXPECT_EQ(entry->NearestRow(9U, 0.0), -1);
}

TEST(PoseDriveLibraryTest, ReplaceKeepsTheOldEntryAliveForItsUsers) {
    SKIP_WITHOUT_RUST();
    Fixture fixture;
    ASSERT_TRUE(fixture.Build());
    PoseDatabaseLibrary library;
    EXPECT_EQ(library.Replace("moves", fixture.database, fixture.bindings).code, LibraryCode::NotLoaded);
    ASSERT_TRUE(library.Add("moves", fixture.database, fixture.bindings).IsOk());
    const auto before = library.Find("moves");
    Fixture other;
    ASSERT_TRUE(other.Build());
    ASSERT_TRUE(library.Replace("moves", other.database, other.bindings).IsOk());
    EXPECT_NE(library.Find("moves"), before);
    EXPECT_NE(before->database, nullptr);
}

// Settings ------------------------------------------------------------------------------------------------------

/// What a graph does around a node: keeps what plays, moves its clock on, and answers parameter reads.
class PoseSearchNodeTest : public ::testing::Test {
protected:
    void SetUp() override {
        SKIP_WITHOUT_RUST();
        ASSERT_TRUE(fixture.Build());
        library = std::make_shared<PoseDatabaseLibrary>();
    }
    void Load() {
        ASSERT_TRUE(library->Add("moves", fixture.database, fixture.bindings).IsOk());
    }
    void MakeNode(const std::vector<NodeSetting>& settings) {
        node = CreatePoseSearchNode(settings, library, SearchSettings{});
        ASSERT_NE(node, nullptr);
        playing = false;
        playingClip = 0U;
        playingTime = 0.0;
        speed = 1.0F;
    }
    void SetMove(const float forward) {
        move = Math::Vector3{0.0F, 0.0F, forward};
    }
    /// One graph step; true when something is playing afterwards.
    bool Step(const float seconds = 0.1F) {
        StepInput input;
        input.deltaSeconds = seconds;
        input.playing = playing;
        input.playingClip = playingClip;
        input.playingTimeSeconds = playingTime;
        input.vectorParameter = [this](const std::string& name, Math::Vector3& out) {
            if (name == "move" || name == "want") {
                out = move;
                return true;
            }
            if (name == "now") {
                out = current;
                return true;
            }
            const auto at = positions.find(name);
            if (at == positions.end()) {
                return false;
            }
            out = at->second;
            return true;
        };
        if (fakeWorld != nullptr) {
            input.raycast = [this](const Math::Vector3& origin, const Math::Vector3& direction, const float range,
                                   std::uint32_t, ProbeHit& hit) { return fakeWorld->Cast(origin, direction, range, hit); };
        }
        input.numberParameter = [this](const std::string& name, double& out) {
            const auto found = numbers.find(name);
            if (found == numbers.end()) {
                return false;
            }
            out = found->second;
            return true;
        };
        if (const std::optional<Playback> change = node->Step(input)) {
            playing = true;
            playingClip = change->clip;
            playingTime = change->timeSeconds;
            speed = change->speed;
        }
        if (playing) {
            playingTime += static_cast<double>(seconds) * static_cast<double>(speed);
        }
        return playing;
    }
    [[nodiscard]] const PoseSearchNode& Node() const {
        return *node;
    }

    Fixture fixture;
    std::shared_ptr<PoseDatabaseLibrary> library;
    std::unique_ptr<PoseSearchNode> node;
    Math::Vector3 move;
    Math::Vector3 current;
    std::map<std::string, double> numbers;
    const Testing::FakeWorld* fakeWorld = nullptr;
    std::map<std::string, Math::Vector3> positions;
    bool playing = false;
    ClipGuid playingClip = 0U;
    double playingTime = 0.0;
    float speed = 1.0F;
};

// The settings the editor offers --------------------------------------------------------------------------------

/// A setting at a value, as the editor writes it.
NodeSetting FieldSetting(const SearchField& field, const double number) {
    NodeSetting setting;
    setting.name = std::string(field.name);
    if (field.kind == SearchFieldKind::Switch) {
        setting.kind = SettingKind::Bool;
    }
    setting.value = static_cast<float>(number);
    return setting;
}

TEST_F(PoseSearchNodeTest, EveryFieldTheEditorOffersIsASettingTheNodeAcceptsAtItsWholeRange) {
    Load();
    const std::vector<SearchField>& fields = PoseSearchFields();
    EXPECT_LE(fields.size(), 42U) << "leaves room under the node's 64 settings for bind.* and category.*";
    std::set<std::string_view> names;
    const auto problem = [&](NodeSetting extra) {
        std::vector<NodeSetting> settings = Standard();
        std::erase_if(settings, [&](const NodeSetting& s) { return s.name == extra.name; });
        settings.push_back(std::move(extra));
        return ValidatePoseSearchSettings(settings, *library, SearchSettings{});
    };
    for (const SearchField& field : fields) {
        EXPECT_TRUE(names.insert(field.name).second) << field.name << " is offered twice";
        EXPECT_FALSE(field.label.empty()) << field.name;
        EXPECT_FALSE(field.tooltip.empty()) << field.name;
        switch (field.kind) {
        case SearchFieldKind::Number:
            EXPECT_EQ(problem(FieldSetting(field, field.defaultNumber)), "") << field.name << " at its default";
            EXPECT_EQ(problem(FieldSetting(field, field.minimum)), "") << field.name << " at its minimum";
            EXPECT_EQ(problem(FieldSetting(field, field.maximum)), "") << field.name << " at its maximum";
            EXPECT_NE(problem(FieldSetting(field, field.minimum - 1.0)), "") << field.name << " below its minimum";
            EXPECT_NE(problem(FieldSetting(field, field.maximum + 1.0)), "") << field.name << " above its maximum";
            EXPECT_GE(field.defaultNumber, field.minimum) << field.name;
            EXPECT_LE(field.defaultNumber, field.maximum) << field.name;
            break;
        case SearchFieldKind::Switch:
            EXPECT_EQ(problem(FieldSetting(field, 0.0)), "") << field.name;
            if (field.name == "traversal.only") {
                EXPECT_NE(problem(FieldSetting(field, 1.0)).find("traversal.rules"), std::string::npos);
                auto traversalSettings = Standard();
                traversalSettings.push_back(FieldSetting(field, 1.0));
                traversalSettings.push_back(Text("traversal.rules", "course"));
                traversalSettings.push_back(Text("probe.position", "feet"));
                const TraversalLibrary traversals;
                EXPECT_EQ(ValidatePoseSearchSettings(traversalSettings, *library, SearchSettings{}, nullptr, &traversals), "");
            } else {
                EXPECT_EQ(problem(FieldSetting(field, 1.0)), "") << field.name;
            }
            break;
        case SearchFieldKind::Text:
            EXPECT_EQ(problem(Text(std::string(field.name), "")), "") << field.name << " empty: not used";
            break;
        default:
            break;   // the project's assets: the graph node resolves them (see the runtime loading test)
        }
    }
}

TEST_F(PoseSearchNodeTest, ANodeHoldingEveryOfferedSettingAtItsDefaultActsLikeOneHoldingNone) {
    Load();
    std::vector<NodeSetting> everything = Standard();
    for (const SearchField& field : PoseSearchFields()) {
        if ((field.kind != SearchFieldKind::Number && field.kind != SearchFieldKind::Switch && field.kind != SearchFieldKind::Text) ||
            std::ranges::any_of(everything, [&](const NodeSetting& s) { return s.name == field.name; })) {
            continue;
        }
        everything.push_back(field.kind == SearchFieldKind::Text ? Text(std::string(field.name), "") : FieldSetting(field, field.defaultNumber));
    }
    ASSERT_EQ(ValidatePoseSearchSettings(everything, *library, SearchSettings{}), "");
    const auto run = [&](const std::vector<NodeSetting>& settings) {
        MakeNode(settings);
        std::vector<std::pair<ClipGuid, double>> played;
        for (int i = 0; i < 40; ++i) {
            SetMove(i < 20 ? 0.5F : 2.0F);
            static_cast<void>(Step());
            played.emplace_back(playingClip, playingTime);
        }
        return played;
    };
    const auto plain = run(Standard());
    const auto full = run(everything);
    EXPECT_EQ(plain, full);
    EXPECT_NE(plain.front().first, 0U);
}

TEST_F(PoseSearchNodeTest, ValidationNamesWhatIsWrong) {
    Load();
    const auto problem = [&](const std::vector<NodeSetting>& settings) {
        return ValidatePoseSearchSettings(settings, *library, SearchSettings{});
    };
    EXPECT_EQ(problem(Standard()), "");
    EXPECT_NE(problem({}).find("database"), std::string::npos);
    auto extra = Standard();
    extra.push_back(Number("searchIntervall", 1.0F));
    EXPECT_NE(problem(extra).find("searchIntervall"), std::string::npos);
    auto range = Standard();
    range.push_back(Number("candidates", 500.0F));
    EXPECT_NE(problem(range).find("candidates"), std::string::npos);
    auto wrongKind = Standard();
    wrongKind.push_back(Text("blend", "soon"));
    EXPECT_NE(problem(wrongKind).find("blend"), std::string::npos);
    auto badTag = Standard();
    badTag.push_back(Text("forbidTags", "sprint"));
    EXPECT_NE(problem(badTag).find("sprint"), std::string::npos);
    auto badChannel = Standard();
    badChannel.push_back(Text("bind.speed", "move"));
    EXPECT_NE(problem(badChannel).find("speed"), std::string::npos);
}

TEST_F(PoseSearchNodeTest, ASettingForADatabaseNotYetLoadedIsNotAnError) {
    EXPECT_EQ(ValidatePoseSearchSettings(Standard(), *library, SearchSettings{}), "");
}

TEST_F(PoseSearchNodeTest, ASettingsErrorMakesNoNode) {
    EXPECT_EQ(CreatePoseSearchNode({}, library, SearchSettings{}), nullptr);
    EXPECT_EQ(CreatePoseSearchNode(Standard(), nullptr, SearchSettings{}), nullptr);
}

// Running -------------------------------------------------------------------------------------------------------

TEST_F(PoseSearchNodeTest, WithoutADatabaseTheNodeSaysSoAndShowsNoPose) {
    MakeNode(Standard());
    EXPECT_FALSE(Step()) << "nothing is playing, so the graph has no pose";
    EXPECT_EQ(Node().LastDecision().reason, PoseSearchReason::NoDatabase);
    EXPECT_EQ(playingClip, 0U);
    Load();
    SetMove(0.5F);
    ASSERT_TRUE(Step());
    EXPECT_EQ(Node().LastDecision().reason, PoseSearchReason::Initial) << "the database arriving later is picked up";
    EXPECT_EQ(playingClip, kSlowGuid);
}

TEST_F(PoseSearchNodeTest, TheQueryPicksTheClipThatMatchesAndSwitchesWhenItChanges) {
    Load();
    MakeNode(Standard());
    SetMove(0.5F);
    ASSERT_TRUE(Step());
    EXPECT_EQ(playingClip, kSlowGuid);
    EXPECT_EQ(Node().LastDecision().reason, PoseSearchReason::Initial);
    EXPECT_TRUE(Node().LastDecision().switched);

    // Same demand: it stays, and says why.
    for (int i = 0; i < 4; ++i) {
        ASSERT_TRUE(Step());
    }
    EXPECT_EQ(playingClip, kSlowGuid);
    EXPECT_NE(Node().LastDecision().reason, PoseSearchReason::BetterMatch);

    SetMove(2.0F);
    bool switched = false;
    for (int i = 0; i < 5 && !switched; ++i) {
        ASSERT_TRUE(Step());
        switched = playingClip == kFastGuid;
    }
    EXPECT_TRUE(switched);
    EXPECT_EQ(Node().LastDecision().clipId, "fast");
    EXPECT_NE(Node().Explain().find("better match"), std::string::npos) << Node().Explain();
    EXPECT_GE(Node().Searches(), 2U);
}

TEST_F(PoseSearchNodeTest, ATimeWarpedCopyPlaysItsClipFasterAndMirroredCopiesAreNeverPlayed) {
    // Both clips with a mirrored copy and a copy at twice the speed; no joint is paired because the schema reads none.
    MirrorTable table;
    table.pairs = {MirrorPair{"LeftHand", "RightHand"}};
    BuildClip slow{fixture.slow.get(), true, 1U, {}};
    BuildClip fast{fixture.fast.get(), true, 2U, {}};
    for (BuildClip* clip : {&slow, &fast}) {
        clip->addMirrored = true;
        clip->timeWarps = {2.0F};
    }
    BuildOptions options;
    options.index = IndexChoice::Linear;
    options.mirror = &table;
    fixture.database = std::make_shared<PoseDatabase>();
    ASSERT_TRUE(BuildPoseDatabase(fixture.schema, std::vector<BuildClip>{slow, fast}, options, *fixture.database).IsOk());
    ASSERT_EQ(fixture.database->Clips().size(), 8U);
    Load();
    MakeNode(Standard());

    // 4 m/s is what the fast clip gives at twice its speed.
    SetMove(4.0F);
    ASSERT_TRUE(Step());
    EXPECT_EQ(playingClip, kFastGuid);
    EXPECT_FLOAT_EQ(speed, 2.0F);
    const DatabaseClip& chosen = fixture.database->Clips()[static_cast<std::size_t>(library->Find("moves")->ClipOf(kFastGuid))];
    EXPECT_EQ(chosen.id, "fast");

    // The next steps keep that copy as the playing one: no needless switch back to the clip at its own speed.
    for (int i = 0; i < 6; ++i) {
        ASSERT_TRUE(Step());
    }
    EXPECT_FLOAT_EQ(speed, 2.0F);
    EXPECT_EQ(playingClip, kFastGuid);

    // Whatever was chosen along the way, it was never a mirrored copy.
    const DatabaseSample sample = fixture.database->Sample(Node().LastDecision().row);
    EXPECT_FALSE(fixture.database->Clips()[sample.clip].mirrored);
}

TEST_F(PoseSearchNodeTest, ATagFilterRestrictsTheChoice) {
    Load();
    auto settings = Standard();
    settings.push_back(Text("forbidTags", "run"));
    MakeNode(settings);
    SetMove(2.0F);   // asks for the fast clip, which is tagged run
    ASSERT_TRUE(Step());
    EXPECT_EQ(playingClip, kSlowGuid);

    auto onlyRun = Standard();
    onlyRun.push_back(Text("requireTags", "walk, run"));   // no sample carries both
    MakeNode(onlyRun);
    EXPECT_FALSE(Step()) << "no candidate, so nothing plays";
    EXPECT_EQ(Node().LastDecision().reason, PoseSearchReason::NoCandidate);
}

TEST_F(PoseSearchNodeTest, AnUnboundChannelKeepsTheContinuingPose) {
    Load();
    MakeNode({Text("database", "moves"), Number("searchInterval", 0.1F), Number("minimumSwitch", 0.0F)});
    SetMove(2.0F);   // nothing binds it
    ASSERT_TRUE(Step());
    const ClipGuid first = playingClip;
    for (int i = 0; i < 10; ++i) {
        ASSERT_TRUE(Step());
    }
    EXPECT_EQ(playingClip, first) << "with no demand there is nothing to pull it away";
}

TEST_F(PoseSearchNodeTest, AOneValueChannelIsBoundToANumberParameter) {
    // A database that knows only when in its clips a pose is: asking for 2 s lands near 2 s, asking for 0.5 s near 0.5 s.
    fixture.schema = MoveSchema();
    FeatureChannel time;
    time.id = "time";
    time.kind = ChannelKind::ClipTime;
    fixture.schema.channels = {time};
    ASSERT_TRUE(fixture.Build());
    library = std::make_shared<PoseDatabaseLibrary>();
    Load();
    MakeNode({Text("database", "moves"), Text("bind.time", "when"), Number("searchInterval", 0.1F), Number("minimumSwitch", 0.0F),
              Number("blend", 0.0F)});
    numbers["when"] = 2.0;
    ASSERT_TRUE(Step(0.0F));
    EXPECT_NEAR(playingTime, 2.0, 0.1);
    node = CreatePoseSearchNode({Text("database", "moves"), Text("bind.time", "when"), Number("searchInterval", 0.1F),
                                 Number("minimumSwitch", 0.0F), Number("blend", 0.0F)}, library, SearchSettings{});
    playing = false;
    numbers["when"] = 0.5;
    ASSERT_TRUE(Step(0.0F));
    EXPECT_NEAR(playingTime, 0.5, 0.1);
}

// Recorded path -------------------------------------------------------------------------------------------------

class HistoryNodeTest : public PoseSearchNodeTest {
protected:
    /// A database that knows where the root was one second ago: 0.5 m behind in the slow clip, 2 m in the fast one.
    void LoadPastDatabase() {
        fixture.schema = MoveSchema();
        FeatureChannel past;
        past.id = "past";
        past.kind = ChannelKind::TrajectoryPosition;
        past.offsetsSeconds = {-1.0F};
        fixture.schema.channels = {past};
        ASSERT_TRUE(fixture.Build());
        library = std::make_shared<PoseDatabaseLibrary>();
        Load();
    }
    static std::vector<NodeSetting> Recording(std::vector<NodeSetting> extra = {}) {
        std::vector<NodeSetting> settings{Text("database", "moves"), Text("history.position", "me"), Number("searchInterval", 0.1F),
                                          Number("minimumSwitch", 0.0F), Number("blend", 0.0F)};
        settings.insert(settings.end(), extra.begin(), extra.end());
        return settings;
    }
    /// The character walks `perStep` metres each 0.1 s step along +Z, facing it, for `steps` steps.
    void Walk(const float perStep, const int steps) {
        for (int i = 0; i < steps; ++i) {
            walked += perStep;
            positions["me"] = Math::Vector3{0.0F, 0.0F, walked};
            ASSERT_TRUE(Step());
        }
    }
    float walked = 0.0F;
};

TEST_F(HistoryNodeTest, ACharacterThatReallyMovedFastLooksForTheClipThatCameFromBehind) {
    LoadPastDatabase();
    MakeNode(Recording());
    Walk(0.2F, 15);   // 2 m/s for 1.5 s: one second ago it was 2 m behind
    EXPECT_EQ(playingClip, kFastGuid);
}

TEST_F(HistoryNodeTest, ACharacterThatReallyMovedSlowlyLooksForTheSlowClip) {
    LoadPastDatabase();
    MakeNode(Recording());
    Walk(0.05F, 15);   // 0.5 m/s
    EXPECT_EQ(playingClip, kSlowGuid);
}

TEST_F(HistoryNodeTest, TheNodeSaysWhenTheRecordedPathDoesNotReachBackYet) {
    LoadPastDatabase();
    MakeNode(Recording());
    Walk(0.2F, 2);
    EXPECT_NE(Node().LastDecision().message.find("does not reach back"), std::string::npos);
    Walk(0.2F, 12);
    EXPECT_EQ(Node().LastDecision().message.find("does not reach back"), std::string::npos);
}

TEST_F(HistoryNodeTest, AMissingParameterIsNamedAndTheRecordStartsOver) {
    LoadPastDatabase();
    MakeNode(Recording());
    Walk(0.2F, 15);
    positions.erase("me");
    ASSERT_TRUE(Step());
    EXPECT_NE(Node().LastDecision().message.find("no Vector3 parameter \"me\""), std::string::npos);
}

TEST_F(HistoryNodeTest, ASettingForTheHistoryIsValidated) {
    LoadPastDatabase();
    const auto problem = [&](const std::vector<NodeSetting>& settings) {
        return ValidatePoseSearchSettings(settings, *library, SearchSettings{}, nullptr);
    };
    EXPECT_TRUE(problem(Recording({Text("history.heading", "yaw"), Number("history.seconds", 3.0F)})).empty());
    EXPECT_NE(problem({Text("database", "moves"), Text("history.heading", "yaw")}).find("history.position"), std::string::npos);
    EXPECT_FALSE(problem(Recording({Number("history.seconds", 0.0F)})).empty());
    EXPECT_FALSE(problem(Recording({Number("history.seconds", 11.0F)})).empty());
    EXPECT_TRUE(problem({Text("database", "moves"), Text("history.position", "")}).empty()) << "empty means not used";
}

// Traversal -----------------------------------------------------------------------------------------------------

class TraversalNodeTest : public PoseSearchNodeTest {
protected:
    /// The rule "hurdle" fits an obstacle between 0.5 and 1.4 m and is served by the fast clip (tag "run").
    void SetUpRules() {
        TraversalCondition height;
        height.name = "obstacle.height";
        height.hasMin = height.hasMax = true;
        height.min = 0.5;
        height.max = 1.4;
        TraversalRules rules;
        rules.id = "course";
        rules.rules = {TraversalRule{"hurdle", {height}, {"run"}}};
        traversals = std::make_shared<TraversalLibrary>();
        ASSERT_TRUE(traversals->Set(rules).empty());
        Load();
        world.Add({-50.0F, -1.0F, -50.0F}, {50.0F, 0.0F, 50.0F});
        fakeWorld = &world;
        positions["me"] = Math::Vector3{0.0F, 0.0F, 0.0F};
        numbers["yaw"] = 0.0;
    }
    void MakeTraversalNode(const std::vector<NodeSetting>& extra = {}) {
        std::vector<NodeSetting> settings{Text("database", "moves"), Text("bind.velocity", "move"), Text("probe.position", "me"),
                                          Text("probe.heading", "yaw"), Text("traversal.rules", "course"),
                                          Number("searchInterval", 0.1F), Number("minimumSwitch", 0.0F), Number("blend", 0.0F)};
        settings.insert(settings.end(), extra.begin(), extra.end());
        node = CreatePoseSearchNode(settings, library, SearchSettings{}, nullptr, traversals);
        ASSERT_NE(node, nullptr);
    }
    void StepSome(const int count = 5) {
        for (int i = 0; i < count; ++i) {
            ASSERT_TRUE(Step());
        }
    }
    Testing::FakeWorld world;
    std::shared_ptr<TraversalLibrary> traversals;
};

TEST_F(TraversalNodeTest, OnOpenGroundTheSearchIsOrdinary) {
    SetUpRules();
    MakeTraversalNode();
    SetMove(0.5F);
    StepSome();
    EXPECT_EQ(playingClip, kSlowGuid);
    EXPECT_EQ(Node().LastDecision().message.find("traversal"), std::string::npos);
}

TEST_F(TraversalNodeTest, AnObstacleThatFitsARuleLimitsTheSearchToTheClipsThatServeIt) {
    SetUpRules();
    MakeTraversalNode();
    SetMove(0.5F);   // the pose asked for is the slow clip's
    StepSome(2);
    ASSERT_EQ(playingClip, kSlowGuid);
    world.Add({-2.0F, 0.0F, 1.0F}, {2.0F, 1.0F, 1.5F});   // a hurdle 1 m high, 1 m ahead
    StepSome();
    EXPECT_EQ(playingClip, kFastGuid) << "only the fast clip serves the rule";
    EXPECT_NE(Node().LastDecision().message.find("traversal hurdle"), std::string::npos);
}

TEST_F(TraversalNodeTest, AnObstacleNoRuleFitsDoesNotChangeTheSearch) {
    SetUpRules();
    MakeTraversalNode();
    SetMove(0.5F);
    world.Add({-2.0F, 0.0F, 1.0F}, {2.0F, 2.0F, 1.5F});   // 2 m: no rule
    StepSome();
    EXPECT_EQ(playingClip, kSlowGuid);
}

TEST_F(TraversalNodeTest, TheGraphCanAskForTraversalsOnlyWhenItWantsOne) {
    SetUpRules();
    MakeTraversalNode({Text("traversal.request", "jump")});
    SetMove(0.5F);
    world.Add({-2.0F, 0.0F, 1.0F}, {2.0F, 1.0F, 1.5F});
    numbers["jump"] = 0.0;
    StepSome();
    EXPECT_EQ(playingClip, kSlowGuid) << "not asked for: the hurdle is just something ahead";
    numbers["jump"] = 1.0;
    StepSome();
    EXPECT_EQ(playingClip, kFastGuid);
    numbers.erase("jump");
    StepSome();
    EXPECT_EQ(playingClip, kSlowGuid) << "a request the graph does not answer is no request";
}

TEST_F(TraversalNodeTest, ARuleSetThatIsNotLoadedIsSaidAndTheSearchCarriesOn) {
    SetUpRules();
    traversals->Remove("course");
    MakeTraversalNode();
    SetMove(0.5F);
    world.Add({-2.0F, 0.0F, 1.0F}, {2.0F, 1.0F, 1.5F});
    StepSome();
    EXPECT_EQ(playingClip, kSlowGuid);
    EXPECT_NE(Node().LastDecision().message.find("\"course\" are not loaded"), std::string::npos);
}

TEST_F(TraversalNodeTest, ATraversalOnlyNodePlaysNothingUntilARuleFits) {
    SetUpRules();
    NodeSetting only;
    only.name = "traversal.only";
    only.kind = SettingKind::Bool;
    only.value = 1.0F;
    MakeTraversalNode({only});
    SetMove(0.5F);
    for (int i = 0; i < 3; ++i) {
        EXPECT_FALSE(Step()) << "open ground: nothing to traverse, nothing plays";
    }
    EXPECT_NE(Node().LastDecision().message.find("no traversal to play"), std::string::npos);
    world.Add({-2.0F, 0.0F, 1.0F}, {2.0F, 1.0F, 1.5F});
    StepSome();
    EXPECT_EQ(playingClip, kFastGuid);
    EXPECT_NE(Node().LastDecision().message.find("traversal hurdle"), std::string::npos);
}

TEST_F(TraversalNodeTest, ATraversalOnlyNodeNeedsItsRules) {
    SetUpRules();
    NodeSetting only;
    only.name = "traversal.only";
    only.kind = SettingKind::Bool;
    only.value = 1.0F;
    EXPECT_NE(ValidatePoseSearchSettings({Text("database", "moves"), only}, *library, SearchSettings{}).find("traversal.rules"),
              std::string::npos);
    NodeSetting wrong = Number("traversal.only", 1.0F);
    EXPECT_FALSE(ValidatePoseSearchSettings({Text("database", "moves"), Text("probe.position", "me"), Text("traversal.rules", "course"), wrong},
                                            *library, SearchSettings{}, nullptr, traversals.get())
                     .empty()) << "a number is not a switch";
}

TEST_F(TraversalNodeTest, TheSettingsAreValidated) {
    SetUpRules();
    const auto problem = [&](std::vector<NodeSetting> settings, const bool withLibrary = true) {
        return ValidatePoseSearchSettings(settings, *library, SearchSettings{}, nullptr, withLibrary ? traversals.get() : nullptr);
    };
    const std::vector<NodeSetting> base{Text("database", "moves"), Text("probe.position", "me"), Text("traversal.rules", "course")};
    EXPECT_TRUE(problem(base).empty());
    EXPECT_NE(problem({Text("database", "moves"), Text("traversal.rules", "course")}).find("probe.position"), std::string::npos);
    EXPECT_NE(problem({Text("database", "moves"), Text("traversal.request", "jump")}).find("traversal.rules"), std::string::npos);
    EXPECT_NE(problem(base, false).find("no traversal library"), std::string::npos);
    auto with = [&](NodeSetting extra) {
        std::vector<NodeSetting> settings = base;
        settings.push_back(std::move(extra));
        return settings;
    };
    EXPECT_TRUE(problem(with(Number("shape.faceRange", 3.0F))).empty());
    EXPECT_FALSE(problem(with(Number("shape.faceRange", 0.0F))).empty());
    EXPECT_FALSE(problem(with(Number("shape.maxHeight", 99.0F))).empty());
    EXPECT_TRUE(problem(with(Text("traversal.request", ""))).empty()) << "empty means not used";
    EXPECT_EQ(CreatePoseSearchNode(base, library, SearchSettings{}, nullptr, nullptr), nullptr);

    // The rest of the shape distances, and the face heights as a list.
    EXPECT_TRUE(problem(with(Number("shape.maxWidth", 4.0F))).empty());
    EXPECT_TRUE(problem(with(Number("shape.step", 0.2F))).empty());
    EXPECT_FALSE(problem(with(Number("shape.step", 0.001F))).empty());
    EXPECT_TRUE(problem(with(Text("shape.faceHeights", "0.2,0.8,1.6"))).empty());
    EXPECT_NE(problem(with(Text("shape.faceHeights", "tall"))).find("faceHeights"), std::string::npos);
    EXPECT_FALSE(problem(with(Text("shape.faceHeights", ""))).empty());
}

TEST(EnvironmentProfileNodeTest, AnEnvironmentProfileBecomesNodeSettingsThatTheNodeAccepts) {
    EnvironmentProfile profile;
    profile.id = "yard";
    profile.probe.wallRange = 6.0F;
    profile.shape.faceHeights = {0.2F, 0.8F, 1.6F};
    profile.shape.maxWidth = 4.0F;
    ASSERT_EQ(ValidateEnvironmentProfile(profile), "");
    const std::vector<NodeSetting> settings = NodeSettingsOfProfile(profile);
    const auto find = [&settings](const std::string& name) -> const NodeSetting* {
        for (const NodeSetting& setting : settings) {
            if (setting.name == name) {
                return &setting;
            }
        }
        return nullptr;
    };
    ASSERT_NE(find("probe.wallRange"), nullptr);
    EXPECT_EQ(find("probe.wallRange")->value, 6.0F);
    ASSERT_NE(find("shape.maxWidth"), nullptr);
    EXPECT_EQ(find("shape.maxWidth")->value, 4.0F);
    ASSERT_NE(find("shape.faceHeights"), nullptr);
    EXPECT_EQ(find("shape.faceHeights")->text, "0.200000003,0.800000012,1.60000002");
    // Every one of them is a setting the node reads: with a database, none is refused.
    PoseDatabaseLibrary library;
    std::vector<NodeSetting> all = settings;
    all.push_back(Text("database", "moves"));
    EXPECT_EQ(ValidatePoseSearchSettings(all, library, SearchSettings{}), "");
    // The node's own setting after the profile wins.
    all.push_back(Number("probe.wallRange", 2.0F));
    EXPECT_EQ(ValidatePoseSearchSettings(all, library, SearchSettings{}), "");
}

// Trajectory prediction -----------------------------------------------------------------------------------------

class PredictedPathTest : public PoseSearchNodeTest {
protected:
    void LoadTrajectoryDatabase() {
        fixture.schema = TrajectorySchema();
        ASSERT_TRUE(fixture.Build());
        library = std::make_shared<PoseDatabaseLibrary>();
        Load();
    }
    static std::vector<NodeSetting> Predicting(std::vector<NodeSetting> extra = {}) {
        std::vector<NodeSetting> settings{Text("database", "moves"), Text("predict.velocity", "want"),
                                          Number("searchInterval", 0.1F), Number("minimumSwitch", 0.0F),
                                          Number("blend", 0.0F)};
        settings.insert(settings.end(), extra.begin(), extra.end());
        return settings;
    }
};

TEST_F(PredictedPathTest, TheCharacterLooksForTheClipThatLeadsWhereThePlayerIsGoing) {
    LoadTrajectoryDatabase();
    MakeNode(Predicting({Number("predict.halflife", 0.0F)}));
    SetMove(0.5F);
    ASSERT_TRUE(Step());
    EXPECT_EQ(playingClip, kSlowGuid);
    SetMove(2.0F);
    for (int i = 0; i < 5; ++i) {
        ASSERT_TRUE(Step());
    }
    EXPECT_EQ(playingClip, kFastGuid) << "a player who asks for 2 m/s gets the clip that covers 2 m in a second";
}

TEST_F(PredictedPathTest, LiveTraceCapturesTheScoredQueryAndBothClipPathsOnASuddenTurn) {
    fixture.schema = TrajectorySchema();
    fixture.schema.channels.front().offsetsSeconds = {0.5F, 1.0F};
    auto& end = fixture.fast->bones.front().samples.back().pose.position;
    end.x = end.z;
    end.z = 0.0F;
    ASSERT_TRUE(fixture.Build(Native::Quantization::UInt8));
    Load();
    MakeNode(Predicting({Number("predict.halflife", 0.0F)}));
    node->SetTraceCapture(true);
    SetMove(0.5F);
    ASSERT_TRUE(Step());
    ASSERT_EQ(playingClip, kSlowGuid);
    move = Math::Vector3{2.0F, 0.0F, 0.0F};
    ASSERT_TRUE(Step());
    ASSERT_EQ(playingClip, kFastGuid);
    const auto* frame = node->LastTraceFrame();
    ASSERT_NE(frame, nullptr);
    ASSERT_TRUE(frame->switched);
    EXPECT_EQ(frame->continuing.clip, kSlowGuid);
    EXPECT_EQ(frame->selected.clip, kFastGuid);
    ASSERT_EQ(frame->queryPath.size(), 2U);
    ASSERT_EQ(frame->continuingPath.size(), 2U);
    ASSERT_EQ(frame->selectedPath.size(), 2U);
    EXPECT_FLOAT_EQ(frame->queryPath.front().seconds, 0.5F);
    EXPECT_NEAR(frame->queryPath.back().position[0], 2.0F, 0.01F);
    EXPECT_NEAR(frame->queryPath.back().position[1], 0.0F, 0.01F);
    EXPECT_NEAR(frame->continuingPath.back().position[0], 0.0F, 0.02F);
    EXPECT_NEAR(frame->continuingPath.back().position[1], 0.5F, 0.02F);
    EXPECT_NEAR(frame->selectedPath.back().position[0], 2.0F, 0.02F);
    EXPECT_NEAR(frame->selectedPath.back().position[1], 0.0F, 0.02F);
    EXPECT_FALSE(frame->queryPath.back().facing.has_value());
}

TEST_F(PredictedPathTest, ASlowResponseKeepsTheCharacterOnTheClipItIsIn) {
    LoadTrajectoryDatabase();
    MakeNode(Predicting({Number("predict.halflife", 5.0F), Text("predict.current", "now")}));
    current = Math::Vector3{0.0F, 0.0F, 0.5F};
    SetMove(2.0F);
    ASSERT_TRUE(Step());
    EXPECT_EQ(playingClip, kSlowGuid) << "with a long halflife the next second is still nearly the current speed";
}

TEST_F(PredictedPathTest, AnExplicitBindingWinsOverThePrediction) {
    LoadTrajectoryDatabase();
    MakeNode(Predicting({Text("bind.path", "now")}));
    current = Math::Vector3{0.0F, 0.0F, 0.5F};   // 0.5 m ahead one second from now: the slow clip
    SetMove(2.0F);
    ASSERT_TRUE(Step());
    EXPECT_EQ(playingClip, kSlowGuid);
}

TEST_F(PredictedPathTest, ACharacterToldWhereToGoLooksForTheClipThatGetsThere) {
    LoadTrajectoryDatabase();
    MakeNode({Text("database", "moves"), Text("path.position", "me"), Text("path.target", "goal"),
              Text("path.heading", "yaw"), Number("path.speed", 2.0F), Number("path.arrivalRadius", 0.5F),
              Number("predict.halflife", 0.0F), Number("searchInterval", 0.1F), Number("minimumSwitch", 0.0F),
              Number("blend", 0.0F)});
    positions["me"] = Math::Vector3{5.0F, 0.0F, 5.0F};
    numbers["yaw"] = 1.57079633;   // facing +X
    positions["goal"] = Math::Vector3{25.0F, 0.0F, 5.0F};   // far ahead of it
    ASSERT_TRUE(Step());
    EXPECT_EQ(playingClip, kFastGuid);
    positions["goal"] = Math::Vector3{5.25F, 0.0F, 5.0F};   // a quarter metre ahead: it slows to arrive
    for (int i = 0; i < 5; ++i) {
        ASSERT_TRUE(Step());
    }
    EXPECT_EQ(playingClip, kSlowGuid);
    positions.erase("goal");
    ASSERT_TRUE(Step());
    EXPECT_NE(Node().LastDecision().message.find("no Vector3 parameter \"goal\""), std::string::npos);
}

TEST_F(PredictedPathTest, ValidationRefusesHalfAPathOrTwoWaysToSayWhereToGo) {
    const auto problem = [&](const std::vector<NodeSetting>& settings) {
        return ValidatePoseSearchSettings(settings, *library, SearchSettings{});
    };
    EXPECT_EQ(problem({Text("database", "moves"), Text("path.position", "me"), Text("path.target", "goal")}), "");
    EXPECT_NE(problem({Text("database", "moves"), Text("path.target", "goal")}), "");
    EXPECT_NE(problem({Text("database", "moves"), Text("path.position", "me")}), "");
    EXPECT_NE(problem({Text("database", "moves"), Text("path.heading", "yaw")}), "");
    EXPECT_NE(problem({Text("database", "moves"), Text("path.position", "me"), Text("path.target", "goal"),
                       Text("predict.velocity", "want")}),
              "");
    EXPECT_NE(problem({Text("database", "moves"), Text("path.position", "me"), Text("path.target", "goal"),
                       Number("path.speed", -1.0F)}),
              "");
}

TEST_F(PredictedPathTest, ValidationRefusesAHalflifeOrAFacingWithoutAVelocity) {
    const auto problem = [&](const std::vector<NodeSetting>& settings) {
        return ValidatePoseSearchSettings(settings, *library, SearchSettings{});
    };
    EXPECT_EQ(problem(Predicting()), "");
    EXPECT_NE(problem({Text("database", "moves"), Text("predict.facing", "face")}), "");
    EXPECT_NE(problem(Predicting({Number("predict.halflife", -1.0F)})), "");
    EXPECT_NE(problem(Predicting({Number("predict.halflife", 6.0F)})), "");
}

// Movement categories ------------------------------------------------------------------------------------------

class MovementCategoryTest : public PoseSearchNodeTest {
protected:
    static std::vector<NodeSetting> Categorized(std::vector<NodeSetting> extra = {}) {
        std::vector<NodeSetting> settings{Text("database", "moves"), Text("movement.velocity", "move"),
                                          Text("category.walk", "speed=0..1.0; tags=walk"),
                                          Text("category.run", "speed=1.0..6; tags=run"),
                                          Number("searchInterval", 0.1F), Number("minimumSwitch", 0.0F),
                                          Number("blend", 0.0F)};
        settings.insert(settings.end(), extra.begin(), extra.end());
        return settings;
    }
};

TEST_F(MovementCategoryTest, TheCategoryOfTheWantedVelocityChoosesWhichPosesServe) {
    Load();
    MakeNode(Categorized());   // nothing is bound: only the category decides
    SetMove(0.5F);
    ASSERT_TRUE(Step());
    EXPECT_EQ(playingClip, kSlowGuid);
    EXPECT_EQ(Node().MovementCategoryId(), "walk");
    SetMove(2.0F);
    for (int i = 0; i < 5; ++i) {
        ASSERT_TRUE(Step());
    }
    EXPECT_EQ(playingClip, kFastGuid);
    EXPECT_EQ(Node().MovementCategoryId(), "run");
}

TEST_F(MovementCategoryTest, AStateOfTheGraphCanChooseTheCategoryAsWellAsTheVelocity) {
    Load();
    MakeNode({Text("database", "moves"), Text("category.walk", "param.mode=0; tags=walk"),
              Text("category.run", "param.mode=1; tags=run"), Number("searchInterval", 0.1F),
              Number("minimumSwitch", 0.0F), Number("blend", 0.0F)});
    numbers["mode"] = 1.0;
    ASSERT_TRUE(Step());
    EXPECT_EQ(playingClip, kFastGuid) << "no velocity anywhere: a graph number alone picks the poses";
    EXPECT_EQ(Node().MovementCategoryId(), "run");
    numbers["mode"] = 0.0;
    ASSERT_TRUE(Step());
    EXPECT_EQ(playingClip, kSlowGuid);
    EXPECT_EQ(Node().LastDecision().reason, PoseSearchReason::FilterExcludesPlaying);
    numbers.clear();
    ASSERT_TRUE(Step());
    EXPECT_EQ(Node().MovementCategoryId(), "") << "the parameter went away";
}

TEST_F(MovementCategoryTest, WhatTheRaysFindAroundTheCharacterCanChooseTheCategory) {
    Load();
    Testing::FakeWorld world;
    world.Add({-50.0F, -1.0F, -50.0F}, {50.0F, 0.0F, 50.0F});
    fakeWorld = &world;
    MakeNode({Text("database", "moves"), Text("probe.position", "me"), Text("probe.heading", "yaw"),
              Text("category.clear", "param.env.wallDistance=1.0..2.0; tags=walk"),
              Text("category.blocked", "param.env.wallDistance=0..1.0; tags=run"), Number("searchInterval", 0.1F),
              Number("minimumSwitch", 0.0F), Number("blend", 0.0F), Number("movement.parameterMargin", 0.0F)});
    positions["me"] = Math::Vector3{0.0F, 0.0F, 0.0F};
    numbers["yaw"] = 0.0;
    ASSERT_TRUE(Step());
    EXPECT_EQ(Node().MovementCategoryId(), "clear") << "open ground ahead";
    EXPECT_EQ(playingClip, kSlowGuid);
    world.Add({-2.0F, 0.0F, 0.6F}, {2.0F, 1.0F, 1.0F});   // a wall 0.6 m ahead
    ASSERT_TRUE(Step());
    EXPECT_EQ(Node().MovementCategoryId(), "blocked");
    EXPECT_EQ(playingClip, kFastGuid);
    numbers["yaw"] = 3.14159265;   // turn round: the wall is behind
    ASSERT_TRUE(Step());
    EXPECT_EQ(Node().MovementCategoryId(), "clear");
}

TEST_F(MovementCategoryTest, TheEnvironmentNeedsAHostThatCanCastRays) {
    Load();
    MakeNode({Text("database", "moves"), Text("probe.position", "me"),
              Text("category.blocked", "param.env.wallDistance=0..1.0; tags=run"), Number("searchInterval", 0.1F)});
    positions["me"] = Math::Vector3{0.0F, 0.0F, 0.0F};
    fakeWorld = nullptr;
    ASSERT_TRUE(Step()) << "still plays: no category, no restriction";
    EXPECT_EQ(Node().MovementCategoryId(), "");
    EXPECT_NE(Node().LastDecision().message.find("no physics"), std::string::npos);
}

TEST_F(MovementCategoryTest, EnvironmentSettingsAreValidated) {
    Load();
    const auto problem = [&](const std::vector<NodeSetting>& settings) {
        return ValidatePoseSearchSettings(settings, *library, SearchSettings{});
    };
    EXPECT_EQ(problem({Text("database", "moves"), Text("probe.position", "me"),
                       Text("category.a", "param.env.wallDistance=0..1;tags=walk")}),
              "");
    EXPECT_NE(problem({Text("database", "moves"), Text("category.a", "param.env.wallDistance=0..1;tags=walk")}), "")
        << "no probe.position";
    EXPECT_NE(problem({Text("database", "moves"), Text("probe.position", "me"),
                       Text("category.a", "param.env.nothing=0..1;tags=walk")}),
              "")
        << "no such environment number";
    EXPECT_NE(problem({Text("database", "moves"), Text("probe.heading", "yaw")}), "");
    EXPECT_NE(problem({Text("database", "moves"), Text("probe.position", "me"), Number("probe.wallRange", 0.0F)}), "");
}

TEST_F(MovementCategoryTest, AVelocityNoCategoryFitsIsSaidAndKeepsTheSearchOpen) {
    Load();
    MakeNode(Categorized());
    SetMove(50.0F);
    ASSERT_TRUE(Step()) << "still plays something: no category, no restriction";
    EXPECT_EQ(Node().MovementCategoryId(), "");
    EXPECT_NE(Node().LastDecision().message.find("no movement category fits"), std::string::npos);
}

TEST_F(MovementCategoryTest, ValidationNamesWhatIsWrongWithTheCategories) {
    Load();
    const auto problem = [&](const std::vector<NodeSetting>& settings) {
        return ValidatePoseSearchSettings(settings, *library, SearchSettings{});
    };
    EXPECT_EQ(problem(Categorized()), "");
    EXPECT_NE(problem({Text("database", "moves"), Text("category.walk", "speed=0..1;tags=walk")}), "")
        << "no velocity parameter to read";
    EXPECT_EQ(problem({Text("database", "moves"), Text("category.walk", "param.mode=0;tags=walk")}), "")
        << "a category about a parameter needs no velocity";
    EXPECT_NE(problem({Text("database", "moves"), Text("movement.velocity", "move")}), "") << "no category";
    EXPECT_NE(problem(Categorized({Text("category.walk", "speed=0..1;tags=walk")})), "") << "declared twice";
    EXPECT_NE(problem(Categorized({Text("category.bad", "speed=0..1;tags=walk;colour=red")})), "");
    EXPECT_NE(problem(Categorized({Text("requireAnyTags", "run")})), "") << "categories choose the tags";
    EXPECT_NE(problem(Categorized({Text("category.ghost", "speed=0..1;tags=nope")})), "") << "the schema has no such tag";
    EXPECT_NE(problem(Categorized({Text("category.none", "speed=0..1")})), "") << "a category needs tags";
}

// Categories the database offers ----------------------------------------------------------------------------------

class DatabaseCategoryTest : public PoseSearchNodeTest {
protected:
    void LoadWithCategories() {
        const std::vector<LibraryCategory> categories{{"walk", "speed=0..1.0; tags=walk"}, {"run", "speed=1.0..6; tags=run"}};
        ASSERT_TRUE(library->Add("moves", fixture.database, fixture.bindings, categories).IsOk());
    }
    static std::vector<NodeSetting> Settings(std::vector<NodeSetting> extra = {}) {
        std::vector<NodeSetting> settings{Text("database", "moves"), Text("movement.velocity", "move"), Number("searchInterval", 0.1F),
                                          Number("minimumSwitch", 0.0F), Number("blend", 0.0F)};
        settings.insert(settings.end(), extra.begin(), extra.end());
        return settings;
    }
};

TEST_F(DatabaseCategoryTest, TheDatabasesOwnCategoriesChooseWhichPosesServe) {
    LoadWithCategories();
    MakeNode(Settings());   // the node names no category at all
    SetMove(0.5F);
    ASSERT_TRUE(Step());
    EXPECT_EQ(Node().MovementCategoryId(), "walk");
    EXPECT_EQ(playingClip, kSlowGuid);
    SetMove(2.0F);
    for (int i = 0; i < 5; ++i) {
        ASSERT_TRUE(Step());
    }
    EXPECT_EQ(Node().MovementCategoryId(), "run");
    EXPECT_EQ(playingClip, kFastGuid);
}

TEST_F(DatabaseCategoryTest, ACategoryTheNodeNamesWinsOverTheDatabasesOfTheSameId) {
    LoadWithCategories();
    MakeNode(Settings({Text("category.walk", "speed=0..5; tags=run")}));   // the node's "walk" is for fast poses
    SetMove(0.5F);
    ASSERT_TRUE(Step());
    EXPECT_EQ(Node().MovementCategoryId(), "walk");
    EXPECT_EQ(playingClip, kFastGuid);
}

TEST_F(DatabaseCategoryTest, ValidationLooksAtTheDatabasesCategoriesToo) {
    const auto problem = [&](const std::vector<NodeSetting>& settings) {
        return ValidatePoseSearchSettings(settings, *library, SearchSettings{});
    };
    ASSERT_TRUE(library->Add("moves", fixture.database, fixture.bindings, std::vector<LibraryCategory>{{"walk", "speed=0..1; tags=walk"}}).IsOk());
    EXPECT_EQ(problem(Settings()), "") << "movement.velocity needs a category, and the database has one";
    EXPECT_NE(problem({Text("database", "moves"), Text("movement.velocity", "move"), Text("requireAnyTags", "run")}), "")
        << "categories choose the tags";
    EXPECT_NE(problem({Text("database", "moves")}), "") << "a speed category needs a velocity to read";
}

TEST_F(DatabaseCategoryTest, ADatabaseCategoryThatNamesAMissingTagIsRefusedWithItsName) {
    ASSERT_TRUE(library->Add("moves", fixture.database, fixture.bindings, std::vector<LibraryCategory>{{"ghost", "speed=0..1; tags=nope"}}).IsOk());
    const std::string problem = ValidatePoseSearchSettings(Settings(), *library, SearchSettings{});
    EXPECT_NE(problem.find("ghost"), std::string::npos) << problem;
}

TEST_F(DatabaseCategoryTest, TheLibraryRefusesCategoriesItCannotRead) {
    EXPECT_EQ(library->Add("a", fixture.database, fixture.bindings, std::vector<LibraryCategory>{{"bad", "speed=oops"}}).code,
              LibraryCode::InvalidCategory);
    EXPECT_EQ(library->Add("b", fixture.database, fixture.bindings, std::vector<LibraryCategory>{{"x", "speed=0..1; tags=a"}, {"x", "speed=1..2; tags=a"}}).code,
              LibraryCode::InvalidCategory) << "an id twice";
    EXPECT_EQ(library->Count(), 0U);
}

// Clip capabilities ---------------------------------------------------------------------------------------------

class ClipRequirementTest : public PoseSearchNodeTest {
protected:
    void LoadWithFastNeedingAWall() {
        fixture.bindings[1].requirements = {"env.wallDistance=0..1.0"};   // the fast clip is for when something is ahead
        Load();
        world.Add({-50.0F, -1.0F, -50.0F}, {50.0F, 0.0F, 50.0F});
        fakeWorld = &world;
        positions["me"] = Math::Vector3{0.0F, 0.0F, 0.0F};
        numbers["yaw"] = 0.0;
    }
    static std::vector<NodeSetting> Settings() {
        return {Text("database", "moves"), Text("bind.velocity", "move"), Text("probe.position", "me"),
                Text("probe.heading", "yaw"), Number("searchInterval", 0.1F), Number("minimumSwitch", 0.0F),
                Number("blend", 0.0F)};
    }
    Testing::FakeWorld world;
};

TEST_F(ClipRequirementTest, AClipThatCannotBePlayedHereIsNotPicked) {
    LoadWithFastNeedingAWall();
    MakeNode(Settings());
    SetMove(2.0F);   // the query is the fast clip's
    ASSERT_TRUE(Step());
    EXPECT_EQ(playingClip, kSlowGuid) << "open ground: the fast clip is not for here, whatever the query says";
    EXPECT_NE(Node().LastDecision().message.find("refused by their requirements"), std::string::npos);
    world.Add({-2.0F, 0.0F, 0.6F}, {2.0F, 1.0F, 1.0F});   // a wall 0.6 m ahead
    for (int i = 0; i < 5; ++i) {
        ASSERT_TRUE(Step());
    }
    EXPECT_EQ(playingClip, kFastGuid) << "now it can be";
}

TEST_F(ClipRequirementTest, ACharacterLeavesAClipWhoseRequirementsStopHolding) {
    LoadWithFastNeedingAWall();
    world.Add({-2.0F, 0.0F, 0.6F}, {2.0F, 1.0F, 1.0F});
    MakeNode(Settings());
    SetMove(2.0F);
    ASSERT_TRUE(Step());
    ASSERT_EQ(playingClip, kFastGuid);
    world.Clear();
    world.Add({-50.0F, -1.0F, -50.0F}, {50.0F, 0.0F, 50.0F});   // the wall is gone
    ASSERT_TRUE(Step(0.2F));
    EXPECT_EQ(playingClip, kSlowGuid);
    EXPECT_EQ(Node().LastDecision().reason, PoseSearchReason::FilterExcludesPlaying);
}

TEST_F(ClipRequirementTest, WhenNoClipCanBePlayedNothingChanges) {
    fixture.bindings[0].requirements = {"env.wallDistance=0..1.0"};
    LoadWithFastNeedingAWall();   // sets the fast one too; the slow one now needs a wall as well
    fixture.bindings[0].requirements.clear();
    MakeNode(Settings());
    SetMove(2.0F);
    EXPECT_FALSE(Step()) << "with no clip playable here there is nothing to start";
    EXPECT_EQ(Node().LastDecision().reason, PoseSearchReason::NoCandidate);
    EXPECT_NE(Node().LastDecision().message.find("2 clip(s) refused"), std::string::npos) << Node().LastDecision().message;
}

TEST_F(ClipRequirementTest, TheLibraryRefusesARequirementItCannotRead) {
    fixture.bindings[1].requirements = {"env.wallDistance"};
    EXPECT_EQ(library->Add("moves", fixture.database, fixture.bindings).code, LibraryCode::InvalidRequirement);
    EXPECT_EQ(library->Count(), 0U);
}

TEST_F(ClipRequirementTest, ValidationNeedsTheProbeForEnvironmentRequirements) {
    LoadWithFastNeedingAWall();
    const auto problem = [&](const std::vector<NodeSetting>& settings) {
        return ValidatePoseSearchSettings(settings, *library, SearchSettings{});
    };
    EXPECT_EQ(problem(Settings()), "");
    EXPECT_NE(problem({Text("database", "moves"), Text("bind.velocity", "move")}), "") << "a clip needs env.* but there is no probe";
}

TEST_F(ClipRequirementTest, ARequirementOnAGraphNumberNeedsNoProbe) {
    fixture.bindings[1].requirements = {"airborne=1"};
    Load();
    MakeNode({Text("database", "moves"), Text("bind.velocity", "move"), Number("searchInterval", 0.1F),
              Number("minimumSwitch", 0.0F), Number("blend", 0.0F)});
    SetMove(2.0F);
    ASSERT_TRUE(Step());
    EXPECT_EQ(playingClip, kSlowGuid) << "the graph has no such number: not met";
    numbers["airborne"] = 1.0;
    for (int i = 0; i < 5; ++i) {
        ASSERT_TRUE(Step());
    }
    EXPECT_EQ(playingClip, kFastGuid);
}

TEST_F(PoseSearchNodeTest, ASwitchNeedsTheConfiguredImprovement) {
    Load();
    auto settings = Standard();
    settings.push_back(Number("minimumImprovement", 1.0F));   // no candidate can be 100% better
    MakeNode(settings);
    SetMove(0.5F);
    ASSERT_TRUE(Step());
    SetMove(2.0F);
    for (int i = 0; i < 10; ++i) {
        ASSERT_TRUE(Step());
    }
    EXPECT_EQ(playingClip, kSlowGuid);
    EXPECT_EQ(Node().LastDecision().reason, PoseSearchReason::KeepCurrent);
}

TEST_F(PoseSearchNodeTest, ARepeatedQueryComesFromTheCache) {
    Load();
    MakeNode({Text("database", "moves"), Text("bind.velocity", "move"), Number("searchInterval", 0.0F),
              Number("cacheMaxAgeFrames", 60.0F)});
    SetMove(2.0F);
    for (int i = 0; i < 3; ++i) {
        ASSERT_TRUE(Step(0.016F)) << i;
    }
    EXPECT_GE(Node().CacheHits(), 1U);
}

TEST_F(PoseSearchNodeTest, TheNodeIsDeterministic) {
    Load();
    const auto run = [&]() {
        MakeNode(Standard());
        std::vector<ClipGuid> played;
        for (int i = 0; i < 30; ++i) {
            SetMove(i < 10 ? 0.5F : 2.0F);
            EXPECT_TRUE(Step());
            played.push_back(playingClip);
        }
        return played;
    };
    const auto first = run();
    const auto second = run();
    EXPECT_EQ(first, second);
}

TEST_F(PoseSearchNodeTest, ACopyDoesNotShareASearch) {
    Load();
    MakeNode(Standard());
    SetMove(0.5F);
    ASSERT_TRUE(Step());
    const std::unique_ptr<PoseSearchNode> copy = node->Clone();
    ASSERT_NE(copy, nullptr);
    EXPECT_NE(copy.get(), node.get());
    EXPECT_EQ(copy->Searches(), node->Searches());
}

// Routers -------------------------------------------------------------------------------------------------------

/// Two databases (one clip each) and a router "gait" that picks between them from the graph number `gait`.
class RouterNodeTest : public PoseSearchNodeTest {
protected:
    void SetUp() override {
        PoseSearchNodeTest::SetUp();
        routers = std::make_shared<RouterLibrary>();
    }
    std::shared_ptr<PoseDatabase> BuildOne(const std::shared_ptr<PlainClip>& clip) {
        const std::vector<BuildClip> clips{BuildClip{clip.get(), true, 1U, {}}};
        BuildOptions options;
        options.index = IndexChoice::VpTree;
        auto database = std::make_shared<PoseDatabase>();
        EXPECT_TRUE(BuildPoseDatabase(fixture.schema, clips, options, *database).IsOk());
        return database;
    }
    void LoadBoth() {
        const std::vector<LibraryClip> slow{LibraryClip{"slow", kSlowGuid}};
        const std::vector<LibraryClip> fast{LibraryClip{"fast", kFastGuid}};
        if (library->Find("walk_set") == nullptr) {
            ASSERT_TRUE(library->Add("walk_set", BuildOne(fixture.slow), slow).IsOk());
        }
        if (library->Find("run_set") == nullptr) {
            ASSERT_TRUE(library->Add("run_set", BuildOne(fixture.fast), fast).IsOk());
        }
        Router router;
        router.id = "gait";
        router.inputs = {RouterInput{"gait", RouterInputKind::Enum, {{"Walk", 0.0}, {"Run", 1.0}}}};
        RouterCell walk{RouterCellOp::Is, {"Walk"}, 0.0, 0.0};
        RouterCell run{RouterCellOp::Is, {"Run"}, 0.0, 0.0};
        router.routes = {RouterRoute{"walk", {walk}, "walk_set", {}}, RouterRoute{"run", {run}, "run_set", {}}};
        ASSERT_EQ(routers->Set(router), "");
    }
    void MakeRouted(const float hold = 0.15F) {
        node = CreatePoseSearchNode({Text("router", "gait"), Text("bind.velocity", "move"), Number("router.hold", hold),
                                     Number("searchInterval", 0.1F), Number("minimumSwitch", 0.0F), Number("blend", 0.0F)},
                                    library, SearchSettings{}, routers);
        ASSERT_NE(node, nullptr);
        playing = false;
    }
    std::shared_ptr<RouterLibrary> routers;
};

TEST_F(RouterNodeTest, TheRouterPicksTheDatabaseAndAChangeOfRouteIsFollowed) {
    LoadBoth();
    MakeRouted();
    numbers["gait"] = 0.0;
    SetMove(0.5F);
    ASSERT_TRUE(Step());
    EXPECT_EQ(playingClip, kSlowGuid);
    EXPECT_EQ(Node().DatabaseName(), "walk_set");
    EXPECT_EQ(Node().LastDecision().route, "gait/walk");
    EXPECT_EQ(Node().LastDecision().reason, PoseSearchReason::Initial);

    numbers["gait"] = 1.0;
    for (int i = 0; i < 4; ++i) {
        Step();
    }
    EXPECT_EQ(Node().DatabaseName(), "run_set");
    EXPECT_EQ(playingClip, kFastGuid) << "its clips are the only ones left to play";
    EXPECT_EQ(Node().LastDecision().route, "gait/run");
}

TEST_F(RouterNodeTest, AChangeOfRouteHasToHoldBeforeItIsFollowed) {
    LoadBoth();
    MakeRouted(0.5F);
    numbers["gait"] = 0.0;
    SetMove(1.0F);
    ASSERT_TRUE(Step());
    // An input that flips every step never stays long enough.
    for (int i = 0; i < 20; ++i) {
        numbers["gait"] = (i % 2 == 0) ? 1.0 : 0.0;
        Step();
        EXPECT_EQ(Node().DatabaseName(), "walk_set") << "step " << i;
    }
    // Held, it is followed once the time has passed (0.5 s is five 0.1 s steps).
    numbers["gait"] = 1.0;
    for (int i = 0; i < 4; ++i) {
        Step();
        EXPECT_EQ(Node().DatabaseName(), "walk_set") << "step " << i;
    }
    Step();
    Step();
    EXPECT_EQ(Node().DatabaseName(), "run_set");
    EXPECT_EQ(playingClip, kFastGuid);
}

TEST(PoseDriveStartDistanceTest, UsesCumulativeDistanceForSameClipRateAndRecoversAtHandoffAfterIntegration) {
    SKIP_WITHOUT_RUST();
    Fixture fixture;
    fixture.database = std::make_shared<PoseDatabase>();
    const std::vector<BuildClip> clips{
        BuildClip{fixture.slow.get(), true, 1U, {}},
        BuildClip{fixture.fast.get(), false, 2U, {}}};
    BuildOptions options;
    options.quantization = Native::Quantization::Float32;
    options.index = IndexChoice::VpTree;
    ASSERT_TRUE(BuildPoseDatabase(fixture.schema, clips, options, *fixture.database).IsOk());
    auto library = std::make_shared<PoseDatabaseLibrary>();
    ASSERT_TRUE(library->Add("moves", fixture.database, fixture.bindings).IsOk());
    auto configured = Standard();
    configured.push_back(Text("start.distance", "fast; metres; 3; 0:0, 0.25:0.3, 0.75:1.2"));
    for (const bool supports : {false, true}) {
        auto node = CreatePoseSearchNode(configured, library, SearchSettings{});
        ASSERT_TRUE(node);
        StepInput in;
        in.supportsRateOnly = supports;
        in.deltaSeconds = 0.1F;
        in.playing = true;
        in.playingClip = kSlowGuid;
        in.vectorParameter = [](const std::string&, Math::Vector3& out) { out = {0, 0, 2}; return true; };
        double distance = 0.0;
        in.numberParameter = [&](const std::string&, double& out) { out = distance; return true; };
        auto result = node->Step(in);
        ASSERT_TRUE(result);
        EXPECT_EQ(result->clip, kFastGuid);
        EXPECT_FALSE(result->rateOnly);
        if (!supports) {
            EXPECT_FLOAT_EQ(result->speed, 1.0F);
            continue;
        }
        EXPECT_EQ(result->timeSeconds, 0.0);
        EXPECT_FLOAT_EQ(result->speed, 0.0F);
        in.playingClip = kFastGuid;
        result = node->Step(in);
        ASSERT_TRUE(result && result->rateOnly);
        EXPECT_FLOAT_EQ(result->speed, 0.0F);  // no physical movement
        distance = 0.3;
        result = node->Step(in);
        ASSERT_TRUE(result && result->rateOnly);
        EXPECT_FLOAT_EQ(result->speed, 2.5F);
        in.playingTimeSeconds = 0.25;
        result = node->Step(in);
        ASSERT_TRUE(result && result->rateOnly);
        EXPECT_FLOAT_EQ(result->speed, 0.0F);  // repeated cumulative snapshot
        auto jumped = node->Clone();
        distance = 1.2;
        const auto bounded = jumped->Step(in);
        ASSERT_TRUE(bounded && bounded->rateOnly);
        EXPECT_FLOAT_EQ(bounded->speed, 3.0F);
        auto dropped = node->Clone();
        distance = -1.0;
        const auto fallback = dropped->Step(in);
        ASSERT_TRUE(fallback && fallback->rateOnly);
        EXPECT_FLOAT_EQ(fallback->speed, 1.0F);
        distance = 0.75;
        result = node->Step(in);
        ASSERT_TRUE(result && result->rateOnly);
        EXPECT_FLOAT_EQ(result->speed, 2.5F);
        in.playingTimeSeconds = 0.5;
        distance = 20;
        result = node->Step(in);
        ASSERT_TRUE(result && result->rateOnly);
        EXPECT_FLOAT_EQ(result->speed, 2.5F);  // clamp to the end of the authored window
        in.playingTimeSeconds = 0.75;
        result = node->Step(in);
        ASSERT_TRUE(result && result->rateOnly);
        EXPECT_FLOAT_EQ(result->speed, 1.0F);  // normal playrate after handoff
    }
}

TEST(PoseDriveMovementPivotTest, InterruptsStartWithoutApplyingItsRateToPivot) {
    SKIP_WITHOUT_RUST();
    auto run = MakeClip("run", .25F);
    auto start = MakeClip("start", 2.F);
    auto left = MakeClip("left", 1.F);
    auto right = MakeClip("right", 1.F);
    const auto db = std::make_shared<PoseDatabase>();
    const std::vector<BuildClip> assets{
        {run.get(), true, 0, {}}, {start.get(), false, 0, {}},
        {left.get(), false, 0, {}}, {right.get(), false, 0, {}}};
    ASSERT_TRUE(BuildPoseDatabase(MoveSchema(), assets, BuildOptions{}, *db).IsOk());
    auto library = std::make_shared<PoseDatabaseLibrary>();
    ASSERT_TRUE(library->Add("moves", db, std::vector<LibraryClip>{
        {"run", 10U}, {"start", 13U}, {"left", 11U}, {"right", 12U}
    }).IsOk());
    auto settings = Standard();
    settings.push_back(Text("pivot.motion", "actual; wanted; grounded; left; right; .42; .8; 60; 35; 120"));
    settings.push_back(Text("start.distance", "start; travelled; 3; 0:0, .25:.3, .75:1.2"));
    auto node = CreatePoseSearchNode(settings, library, SearchSettings{});
    ASSERT_TRUE(node);
    settings.back() = Text("start.distance", "right; travelled; 3; 0:0, .25:.3, .75:1.2");
    EXPECT_FALSE(CreatePoseSearchNode(settings, library, SearchSettings{}));

    StepInput in;
    in.supportsRateOnly = true;
    in.deltaSeconds = .1F;
    in.playing = true;
    in.playingClip = 10U;
    Math::Vector3 wanted{0, 0, 2.F};
    double distance = 0.0;
    in.vectorParameter = [&](const std::string& name, Math::Vector3& out) {
        out = name == "wanted" ? wanted : Math::Vector3{0, 0, 2.F};
        return true;
    };
    in.numberParameter = [&](const std::string& name, double& out) {
        out = name == "travelled" ? distance : 1.0;
        return name == "travelled" || name == "grounded";
    };

    auto result = node->Step(in);
    ASSERT_TRUE(result);
    EXPECT_EQ(result->clip, 13U);
    EXPECT_FALSE(result->rateOnly);
    EXPECT_FLOAT_EQ(result->speed, 0.F);
    in.playingClip = 13U;
    distance = .3;
    result = node->Step(in);
    ASSERT_TRUE(result && result->rateOnly);
    EXPECT_EQ(result->clip, 13U);
    EXPECT_FLOAT_EQ(result->speed, 2.5F);

    wanted = {2.F, 0, 0};
    in.playingTimeSeconds = .25;
    result = node->Step(in);
    ASSERT_TRUE(result);
    EXPECT_EQ(result->clip, 12U);
    EXPECT_FALSE(result->rateOnly);
    EXPECT_DOUBLE_EQ(result->timeSeconds, 0.0);
    EXPECT_FLOAT_EQ(result->speed, 1.F);

    in.playingClip = 12U;
    in.playingTimeSeconds = .3;
    distance = .9;
    EXPECT_FALSE(node->Step(in)) << "no Start rate or seek while the Pivot clock owns the cut";

    // After the cut releases Pose Search may choose Start again. The new
    // clock uses the newly supplied travel counter, not the old attempt.
    wanted = {0, 0, 2.F};
    distance = 0.0;
    in.playingTimeSeconds = .45;
    result = node->Step(in);
    ASSERT_TRUE(result);
    EXPECT_EQ(result->clip, 13U);
    EXPECT_FALSE(result->rateOnly);
    EXPECT_DOUBLE_EQ(result->timeSeconds, 0.0);
    EXPECT_FLOAT_EQ(result->speed, 0.F);
}

TEST(PoseDriveStartDistanceTest, ValidatesDistanceCurveAndRateAfterIntegration) {
    const auto settings = StartDistanceSettings::Parse("Run; Moved; 3; 0:0, 0.4:0.3, 1:1.3");
    ASSERT_TRUE(settings);
    EXPECT_NEAR(settings->profile.SecondsAt(0.8), 0.7, 1e-6);
    for (const char* bad : {"Run; Moved; 0; 0:0, 1:1", "Run; Moved; 3; 0:1, 1:2", "Run; Moved; 3; 0:0, 1:0"}) {
        EXPECT_FALSE(StartDistanceSettings::Parse(bad)) << bad;
    }
}

TEST_F(RouterNodeTest, AWalkSprintStopCaptureReplaysThroughFreshRuntimeNodes) {
    LoadBoth();
    constexpr ClipGuid kStopGuid = 9U;
    const std::vector<LibraryClip> idleBinding{{"idle", kStopGuid}};
    ASSERT_TRUE(library->Add("stop_set", BuildOne(MakeClip("idle", 0.0F)), idleBinding).IsOk());
    const auto gait = routers->Find("gait");
    ASSERT_NE(gait, nullptr);
    Router router = *gait;
    router.inputs.front().values.push_back({"Stop", 2.0});
    const RouterCell stop{RouterCellOp::Is, {"Stop"}, 0.0, 0.0};
    router.routes.push_back(RouterRoute{"stop", {stop}, "stop_set", {}});
    ASSERT_EQ(routers->Set(router), "");

    const auto run = [&]() {
        MakeRouted(0.25F);
        if (!node) return PoseSearchTraceSnapshot{};
        node->SetTraceCapture(true);
        for (const auto [gaitValue, speed] : {std::pair{0.0, 0.5F}, std::pair{1.0, 2.0F}, std::pair{2.0, 0.0F}}) {
            numbers["gait"] = gaitValue;
            SetMove(speed);
            for (int frame = 0; frame != 4; ++frame) EXPECT_TRUE(Step());
        }
        return node->TraceSnapshot();
    };
    const PoseSearchTraceSnapshot first = run();
    ASSERT_EQ(first.frames.size(), 12U);
    EXPECT_EQ(first, run());
    EXPECT_EQ(first.dropped, 0U);
    EXPECT_EQ(first.frames.front().reason, PoseSearchReason::Initial);
    EXPECT_EQ(first.frames.front().candidate.clip, kSlowGuid);
    EXPECT_EQ(first.frames.front().selected, first.frames.front().candidate);
    const auto& pendingSprint = first.frames[4];
    EXPECT_EQ(pendingSprint.matchedRoute, "gait/run");
    EXPECT_EQ(pendingSprint.requestedDatabase, "run_set");
    EXPECT_EQ(pendingSprint.activeRoute, "gait/walk");
    EXPECT_EQ(pendingSprint.activeDatabase, "walk_set");
    EXPECT_EQ(pendingSprint.continuing.clip, kSlowGuid);
    const auto& stopped = first.frames[10];
    EXPECT_TRUE(stopped.searched);
    EXPECT_TRUE(stopped.switched);
    EXPECT_EQ(stopped.reason, PoseSearchReason::RouteChanged);
    EXPECT_EQ(stopped.playingClip, kFastGuid);
    EXPECT_EQ(stopped.continuing.row, -1) << "the previous clip is not in stop_set";
    EXPECT_EQ(stopped.candidate.clip, kStopGuid);
    EXPECT_EQ(stopped.selected.clip, kStopGuid);
    EXPECT_EQ(stopped.activeRoute, "gait/stop");
}

TEST_F(PoseSearchNodeTest, CaptureDistinguishesACandidateFromThePoseThatContinues) {
    Load();
    auto settings = Standard();
    const auto minimum = std::ranges::find(settings, "minimumSwitch", &NodeSetting::name);
    ASSERT_NE(minimum, settings.end());
    minimum->value = 1.0F;
    MakeNode(settings);
    node->SetTraceCapture(true);
    SetMove(0.5F);
    ASSERT_TRUE(Step());
    SetMove(2.0F);
    ASSERT_TRUE(Step());
    const auto trace = node->TraceSnapshot();
    ASSERT_EQ(trace.frames.size(), 2U);
    const auto& keep = trace.frames.back();
    EXPECT_EQ(keep.reason, PoseSearchReason::KeepCurrent);
    EXPECT_EQ(keep.continuing.clip, kSlowGuid);
    EXPECT_EQ(keep.candidate.clip, kFastGuid);
    EXPECT_EQ(keep.selected, keep.continuing);
    EXPECT_LT(keep.candidateCost, keep.continuingCost);
    EXPECT_FALSE(keep.switched);
}

TEST_F(PoseSearchNodeTest, PerChannelTraceTotalsMatchRealSearchForPaddedAndQuantizedRows) {
    for (const auto quantization : {Native::Quantization::Float32, Native::Quantization::UInt8}) {
        SCOPED_TRACE(static_cast<unsigned>(quantization));
        fixture.schema = TrajectorySchema();
        auto& path = fixture.schema.channels.front();
        path.offsetsSeconds = {0.4F, 0.8F};
        path.weight = 1.8F;
        auto velocity = MoveSchema().channels.front();
        velocity.alignTo = 8U;
        velocity.weight = 0.6F;
        fixture.schema.channels.push_back(std::move(velocity));
        ASSERT_TRUE(fixture.Build(quantization));
        ASSERT_GT(fixture.database->Dimensions(), 7U) << "requires alignment padding";
        library = std::make_shared<PoseDatabaseLibrary>();
        Load();
        auto settings = Standard();
        settings.push_back(Text("predict.velocity", "move"));
        const auto minimum = std::ranges::find(settings, "minimumSwitch", &NodeSetting::name);
        ASSERT_NE(minimum, settings.end());
        minimum->value = 1.0F;
        MakeNode(settings);
        node->SetTraceCapture(true);
        SetMove(0.82F);
        ASSERT_TRUE(Step());
        SetMove(1.55F);
        ASSERT_TRUE(Step());

        const auto trace = node->TraceSnapshot();
        ASSERT_EQ(trace.frames.size(), 2U);
        ASSERT_EQ(trace.frames.front().channelCosts.size(), 2U);
        EXPECT_EQ(trace.frames.front().channelCosts[0].continuing, -1.0F);
        const auto& frame = trace.frames.back();
        ASSERT_EQ(frame.channelCosts.size(), 2U);
        ASSERT_GE(frame.candidate.row, 0);
        ASSERT_GE(frame.continuing.row, 0);
        EXPECT_EQ(frame.channelCosts[0].channelId, "path");
        EXPECT_EQ(frame.channelCosts[1].channelId, "velocity");
        EXPECT_GT(frame.channelCosts[0].candidate, 0.0F);
        EXPECT_GT(frame.channelCosts[1].candidate, 0.0F);
        EXPECT_NEAR(frame.channelCosts[0].candidate + frame.channelCosts[1].candidate, frame.candidateCost, 1.0e-4F);
        EXPECT_NEAR(frame.channelCosts[0].continuing + frame.channelCosts[1].continuing, frame.continuingCost, 1.0e-4F);
    }
}

TEST_F(RouterNodeTest, DecisionCaptureIsOptInBoundedAndNotCopiedToClones) {
    LoadBoth();
    MakeRouted();
    Step();  // no route and capture disabled
    EXPECT_TRUE(node->TraceSnapshot().frames.empty());
    node->SetTraceCapture(true);
    for (std::size_t i = 0U; i < kPoseSearchTraceCapacity + 9U; ++i) Step();
    const auto capture = node->TraceSnapshot();
    ASSERT_EQ(capture.frames.size(), kPoseSearchTraceCapacity);
    EXPECT_EQ(capture.dropped, 9U);
    EXPECT_EQ(capture.frames.front().inputFrame, 11U);
    EXPECT_EQ(capture.frames.back().inputFrame, 1U + kPoseSearchTraceCapacity + 9U);
    EXPECT_EQ(capture.frames.back().reason, PoseSearchReason::NoRoute);
    EXPECT_FALSE(capture.frames.back().searched);
    auto clone = node->Clone();
    ASSERT_NE(clone, nullptr);
    EXPECT_TRUE(clone->TraceSnapshot().frames.empty());
    EXPECT_EQ(node->TraceSnapshot(), capture);
    node->SetTraceCapture(false);
    EXPECT_TRUE(node->TraceSnapshot().frames.empty());
}

TEST_F(RouterNodeTest, LiveCaptureRecordsOnlyTheSelectedRunningNodeAndFreezesWhenDetached) {
    LoadBoth();
    MakeRouted();
    numbers["gait"] = 0.0;
    SetMove(0.5F);
    auto registry = std::make_shared<LivePoseTraceRegistry>();
    auto sibling = node->Clone();
    LivePoseTraceBinding binding(registry), other(registry);
    const ae::LiveGraphOwner owner{13U, 2U, 5U};
    const auto tick = [&](std::optional<ae::LiveGraphOwner> source) {
        binding.BeforeStep(source, *node);
        const auto changed = Step();
        binding.AfterStep(*node);
        return changed;
    };
    EXPECT_TRUE(tick(std::nullopt));
    EXPECT_TRUE(registry->Sources().empty());
    tick(owner);
    other.BeforeStep(owner, *sibling); // Even an identical entity/node identity is a separate evaluator.
    const auto sources = registry->Sources();
    ASSERT_EQ(sources.size(), 2U);
    EXPECT_EQ(sources[0].owner, owner);
    EXPECT_EQ(sources[1].owner, owner);
    EXPECT_NE(sources[0].token, sources[1].token);
    EXPECT_TRUE(node->TraceSnapshot().frames.empty());

    auto capture = registry->Start(sources[0].token);
    ASSERT_NE(capture, nullptr);
    EXPECT_EQ(registry->Start(sources[0].token), nullptr);
    EXPECT_TRUE(capture->Read(0U).recording);
    EXPECT_FALSE(capture->Read(0U).frame);
    numbers["gait"] = 1.0;
    SetMove(4.0F);
    ASSERT_EQ(node->LastDecision().route, "gait/walk");
    for (int i = 0; i < 8; ++i) tick(owner);
    other.BeforeStep(owner, *sibling);
    static_cast<void>(sibling->Step(StepInput{}));
    other.AfterStep(*sibling);
    EXPECT_EQ(sibling->LastTraceFrame(), nullptr);
    const auto live = capture->Read(0U);
    ASSERT_TRUE(live.frame);
    EXPECT_EQ(live.newest, 8U);
    EXPECT_EQ(live.frame->activeDatabase, "run_set");
    const auto first = capture->Read(1U);
    ASSERT_TRUE(first.frame);
    EXPECT_EQ(first.frame->requestedDatabase, "run_set");
    EXPECT_EQ(first.frame->activeDatabase, "walk_set");
    EXPECT_LT(first.frame->inputFrame, live.frame->inputFrame);

    tick(std::nullopt); // No live context: frozen history stays readable, authoring cannot add decisions.
    const auto ended = capture->Read(0U);
    EXPECT_FALSE(ended.connected);
    EXPECT_FALSE(ended.recording);
    EXPECT_EQ(ended.frame, live.frame);
    EXPECT_EQ(node->LastTraceFrame(), nullptr);
    EXPECT_EQ(registry->Start(sources[0].token), nullptr);
    tick(ae::LiveGraphOwner{13U, 3U, 5U});
    const auto next = registry->Sources();
    ASSERT_EQ(next.size(), 2U);
    EXPECT_GT(next.back().token, sources[1].token);
    EXPECT_EQ(next.back().owner.generation, 3U);
}

TEST_F(RouterNodeTest, LiveCaptureRearmAndRingNavigationDoNotReuseAStoppedCapture) {
    LoadBoth();
    MakeRouted();
    auto registry = std::make_shared<LivePoseTraceRegistry>();
    LivePoseTraceBinding binding(registry);
    const ae::LiveGraphOwner owner{2U, 6U, 7U};
    const auto tick = [&] {
        binding.BeforeStep(owner, *node);
        static_cast<void>(Step());
        binding.AfterStep(*node);
    };
    tick();
    const auto token = registry->Sources().front().token;
    auto stopped = registry->Start(token);
    ASSERT_NE(stopped, nullptr);
    tick();
    stopped->Stop();
    auto rearmed = registry->Start(token);
    ASSERT_NE(rearmed, nullptr);
    for (std::size_t i = 0; i < kPoseSearchTraceCapacity + 11U; ++i) tick();
    binding.AfterStep(*node); // An unchanged decision is not appended twice.
    const auto clipped = rearmed->Read(1U);
    ASSERT_TRUE(clipped.frame);
    EXPECT_EQ(clipped.oldest, 12U);
    EXPECT_EQ(clipped.newest, kPoseSearchTraceCapacity + 11U);
    EXPECT_EQ(clipped.displayed, clipped.oldest);
    EXPECT_EQ(rearmed->Read(0U).displayed, clipped.newest);
    const auto frozen = stopped->Read(0U);
    ASSERT_TRUE(frozen.frame);
    EXPECT_EQ(frozen.newest, 1U);
    EXPECT_EQ(frozen.frame->inputFrame, 2U);
    rearmed.reset(); // Closing the only observing workspace disarms the graph at its next step.
    tick();
    EXPECT_EQ(node->LastTraceFrame(), nullptr);
}

TEST_F(RouterNodeTest, WhenNoRowHoldsTheNodeSaysWhyAndKeepsPlaying) {
    LoadBoth();
    MakeRouted();
    numbers["gait"] = 0.0;
    SetMove(0.5F);
    ASSERT_TRUE(Step());
    const ClipGuid before = playingClip;
    numbers.clear();   // the graph no longer has the input
    EXPECT_TRUE(Step());
    EXPECT_EQ(playingClip, before);
    EXPECT_EQ(Node().LastDecision().reason, PoseSearchReason::NoRoute);
    EXPECT_NE(Node().LastDecision().message.find("missing input \"gait\""), std::string::npos) << Node().LastDecision().message;
}

TEST_F(RouterNodeTest, ARouterThatIsNotLoadedOrADatabaseThatIsMissingIsReported) {
    LoadBoth();
    MakeRouted();
    routers->Remove("gait");
    numbers["gait"] = 0.0;
    SetMove(0.5F);
    EXPECT_FALSE(Step());
    EXPECT_EQ(Node().LastDecision().reason, PoseSearchReason::NoDatabase);
    EXPECT_NE(Node().LastDecision().message.find("router"), std::string::npos);

    LoadBoth();   // the router is back, but now the walk database goes away
    library->Remove("walk_set");
    MakeRouted();
    EXPECT_FALSE(Step());
    EXPECT_EQ(Node().LastDecision().reason, PoseSearchReason::NoDatabase);
    EXPECT_NE(Node().LastDecision().message.find("walk_set"), std::string::npos);
}

TEST_F(RouterNodeTest, SettingsNeedExactlyOneOfDatabaseAndRouter) {
    LoadBoth();
    const auto problem = [&](const std::vector<NodeSetting>& settings) {
        return ValidatePoseSearchSettings(settings, *library, SearchSettings{}, routers.get());
    };
    EXPECT_EQ(problem({Text("router", "gait"), Text("bind.velocity", "move")}), "");
    EXPECT_NE(problem({Text("database", "walk_set"), Text("router", "gait")}), "") << "both";
    EXPECT_NE(problem({Text("bind.velocity", "move")}), "") << "neither";
    EXPECT_NE(ValidatePoseSearchSettings({Text("router", "gait")}, *library, SearchSettings{}, nullptr), "") << "no router library";
    EXPECT_NE(problem({Text("router", "gait"), Number("router.hold", -1.0F)}), "");
    // Settings are checked against every database the router can give.
    const std::string bad = problem({Text("router", "gait"), Text("requireTags", "no_such_tag")});
    EXPECT_NE(bad.find("walk_set"), std::string::npos) << bad;
    EXPECT_EQ(CreatePoseSearchNode({Text("router", "gait")}, library, SearchSettings{}, nullptr), nullptr);
}

} // namespace
} // namespace AE::PoseDrive
