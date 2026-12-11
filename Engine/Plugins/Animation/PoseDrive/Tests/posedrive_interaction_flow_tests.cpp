// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "posedrive_takedown_flow.h"

#include <cmath>
#include <numbers>

#include <gtest/gtest.h>

namespace AE::PoseDrive {
namespace {

constexpr float kPi = std::numbers::pi_v<float>;

/// Anchored on the victim, whose own anchor is the origin: the victim stays where it stands and the attacker is the one
/// that has to come 1 m behind it, facing it.
std::shared_ptr<const TakedownSet> MakeSet() {
    auto set = std::make_shared<TakedownSet>();
    set->id = "silent";
    TakedownRow row;
    row.id = "rear";
    row.attacker = "actor";
    row.victim = "target";
    row.pair.id = "rear";
    row.pair.leader = "actor";
    row.pair.roles = {InteractionRole{"actor", "strike", PlanarPose{{0.0F, 0.0F, 1.0F}, 0.0F}, {}},
                      InteractionRole{"target", "fall", PlanarPose{}, {}}};
    row.anchor = AnchorSide::Victim;
    row.toleranceGround = 0.2F;
    row.toleranceTurn = 0.3F;
    row.exit.victim = Handoff{HandoffKind::Clip, "slump", 0.2F, {}};
    row.interrupted.victim = Handoff{HandoffKind::Ragdoll, {}, 0.0F, {0.0F, 1.0F, 3.0F}};
    set->rows = {row};
    return set;
}

bool Durations(const std::string& clip, double& seconds) {
    if (clip == "strike") {
        seconds = 2.0;
        return true;
    }
    if (clip == "fall") {
        seconds = 3.0;
        return true;
    }
    return false;
}

const PlanarPose kVictim{{0.0F, 0.0F, 5.0F}, 0.0F};

/// The flow, started and brought to the point where the clips play: the attacker follows `moveTo` each frame.
struct Running final {
    std::shared_ptr<TakedownFlow> flow;
    PlanarPose attacker;
    double now = 0.0;
    FlowFrame last;
};

Running Start(const PlanarPose& attacker = PlanarPose{{0.0F, 0.0F, 2.0F}, 0.0F}, const TakedownFlowOptions& options = {}) {
    Running running;
    const auto started = TakedownFlow::Begin(MakeSet(), 0U, "ann", "bo", Durations, 0.0, options);
    EXPECT_EQ(started.problem, "");
    running.flow = started.flow;
    running.attacker = attacker;
    return running;
}

FlowFrame Step(Running& run, const double dt) {
    run.now += dt;
    run.last = run.flow->Update(run.now, run.attacker, kVictim);
    if (run.last.attacker.phase == DirectivePhase::Approach) {
        run.attacker = run.last.attacker.moveTo;
    }
    return run.last;
}

Running Playing() {
    Running run = Start();
    for (int i = 0; i < 200 && run.flow->State() == FlowState::Approaching; ++i) {
        Step(run, 0.05);
    }
    EXPECT_EQ(run.flow->State(), FlowState::Playing);
    return run;
}

TEST(TakedownFlowTest, ItWillNotStartWithoutTheRowTheCharactersAndTheClips) {
    const auto set = MakeSet();
    EXPECT_NE(TakedownFlow::Begin(nullptr, 0U, "ann", "bo", Durations, 0.0).problem, "");
    EXPECT_NE(TakedownFlow::Begin(set, 3U, "ann", "bo", Durations, 0.0).problem.find("no such"), std::string::npos);
    EXPECT_NE(TakedownFlow::Begin(set, 0U, "ann", "ann", Durations, 0.0).problem.find("two different"), std::string::npos);
    EXPECT_NE(TakedownFlow::Begin(set, 0U, "", "bo", Durations, 0.0).problem.find("two different"), std::string::npos);
    EXPECT_NE(TakedownFlow::Begin(set, 0U, "ann", "bo", [](const std::string&, double&) { return false; }, 0.0).problem.find("not known"),
              std::string::npos);
    EXPECT_NE(TakedownFlow::Begin(set, 0U, "ann", "bo", Durations, std::nan("")).problem, "");
}

TEST(TakedownFlowTest, TheAttackerIsBroughtToItsPlaceAStepAtATimeAndTheVictimIsLeftAlone) {
    Running run = Start(PlanarPose{{0.0F, 0.0F, 0.0F}, 1.0F});
    const FlowFrame first = Step(run, 0.1);
    EXPECT_EQ(first.state, FlowState::Approaching);
    EXPECT_EQ(first.attacker.phase, DirectivePhase::Approach);
    EXPECT_EQ(first.victim.phase, DirectivePhase::None);
    EXPECT_NEAR(first.attacker.moveTo.position.z, 0.3F, 1e-4F) << "3 m/s over 0.1 s";
    EXPECT_NEAR(first.attacker.moveTo.yaw, 0.4F, 1e-4F) << "6 rad/s over 0.1 s, toward facing +Z";
    EXPECT_EQ(first.attacker.character, "ann");
    EXPECT_EQ(first.victim.character, "bo");
    FlowFrame frame = first;
    for (int i = 0; i < 100 && frame.state == FlowState::Approaching; ++i) {
        frame = Step(run, 0.1);
    }
    EXPECT_EQ(frame.state, FlowState::Playing);
}

TEST(TakedownFlowTest, WhenBothAreInPlaceTheClipsBeginTogetherAndTheLeaderIsTheClock) {
    Running run = Playing();
    EXPECT_EQ(run.last.attacker.phase, DirectivePhase::Play);
    EXPECT_TRUE(run.last.attacker.startClip);
    EXPECT_TRUE(run.last.victim.startClip);
    EXPECT_EQ(run.last.attacker.clip, "strike");
    EXPECT_EQ(run.last.victim.clip, "fall");
    run.flow->ReportClipTime("ann", 0.5);
    const FlowFrame frame = Step(run, 0.5);
    EXPECT_EQ(frame.state, FlowState::Playing);
    EXPECT_FALSE(frame.attacker.startClip) << "the clips begin once";
    EXPECT_NEAR(frame.victim.clipTime, 0.5, 1e-9) << "the follower follows the leader's clip";
    EXPECT_EQ(frame.victim.rate, 1.0F);
}

TEST(TakedownFlowTest, WhenTheClipsHavePlayedBothGetTheRowsExitHandoffsOnce) {
    Running run = Playing();
    FlowFrame frame = Step(run, 3.1);
    EXPECT_EQ(frame.state, FlowState::Finished);
    EXPECT_TRUE(frame.reason.empty());
    EXPECT_EQ(frame.attacker.phase, DirectivePhase::Handoff);
    EXPECT_EQ(frame.attacker.handoff.kind, HandoffKind::Release);
    EXPECT_EQ(frame.victim.phase, DirectivePhase::Handoff);
    EXPECT_EQ(frame.victim.handoff.kind, HandoffKind::Clip);
    EXPECT_EQ(frame.victim.handoff.clip, "slump");
    frame = Step(run, 0.1);
    EXPECT_EQ(frame.state, FlowState::Finished);
    EXPECT_EQ(frame.attacker.phase, DirectivePhase::None) << "handed over once";
    EXPECT_EQ(frame.victim.phase, DirectivePhase::None);
}

TEST(TakedownFlowTest, AnInterruptionWhilePlayingHandsTheVictimToTheRagdollWithAPushInTheWorld) {
    Running run = Playing();
    run.flow->Interrupt("the attacker was hit");
    run.flow->Interrupt("ignored");
    const FlowFrame frame = Step(run, 0.2);
    EXPECT_EQ(frame.state, FlowState::Interrupted);
    EXPECT_EQ(frame.reason, "the attacker was hit");
    ASSERT_EQ(frame.victim.phase, DirectivePhase::Handoff);
    EXPECT_EQ(frame.victim.handoff.kind, HandoffKind::Ragdoll);
    // The victim faces +Z (yaw 0): its own forward push of 3 stays forward in the world.
    EXPECT_NEAR(frame.victim.worldImpulse.z, 3.0F, 1e-5F);
    EXPECT_NEAR(frame.victim.worldImpulse.y, 1.0F, 1e-5F);
}

TEST(TakedownFlowTest, ThePushIsTurnedByTheWayTheVictimFaces) {
    Running run = Playing();
    run.flow->Interrupt("hit");
    const FlowFrame frame = run.flow->Update(run.now + 0.1, run.attacker, PlanarPose{kVictim.position, kPi / 2.0F});
    ASSERT_EQ(frame.victim.phase, DirectivePhase::Handoff);
    EXPECT_NEAR(frame.victim.worldImpulse.x, 3.0F, 1e-5F) << "facing +X: its forward is the world's +X";
    EXPECT_NEAR(frame.victim.worldImpulse.z, 0.0F, 1e-5F);
}

TEST(TakedownFlowTest, BeforeTheClipsBeganAnInterruptionOnlyLetsBothGo) {
    Running run = Start();
    Step(run, 0.1);
    run.flow->Interrupt("the player cancelled");
    const FlowFrame frame = Step(run, 0.1);
    EXPECT_EQ(frame.state, FlowState::Interrupted);
    EXPECT_EQ(frame.attacker.handoff.kind, HandoffKind::Release);
    EXPECT_EQ(frame.victim.handoff.kind, HandoffKind::Release) << "nothing had been done to the victim yet";
}

TEST(TakedownFlowTest, AnApproachThatNeverArrivesIsGivenUp) {
    TakedownFlowOptions options;
    options.approachSpeed = 0.0F;
    options.approachSeconds = 1.0F;
    Running run = Start(PlanarPose{{0.0F, 0.0F, 0.0F}, 0.0F}, options);
    EXPECT_EQ(Step(run, 0.5).state, FlowState::Approaching);
    const FlowFrame frame = Step(run, 0.6);
    EXPECT_EQ(frame.state, FlowState::Aborted);
    EXPECT_NE(frame.reason.find("in time"), std::string::npos);
    EXPECT_EQ(frame.victim.handoff.kind, HandoffKind::Release);
}

TEST(TakedownFlowTest, ALostCharacterEndsItAndALostOneThatIsNotInItIsIgnored) {
    Running run = Playing();
    run.flow->ReportLost("nobody");
    EXPECT_EQ(Step(run, 0.1).state, FlowState::Playing);
    run.flow->ReportLost("bo");
    const FlowFrame frame = Step(run, 0.1);
    EXPECT_EQ(frame.state, FlowState::Interrupted);
    EXPECT_NE(frame.reason.find("bo"), std::string::npos);
    // After the end nothing more can be said.
    run.flow->Interrupt("late");
    EXPECT_EQ(Step(run, 0.1).state, FlowState::Interrupted);
    EXPECT_EQ(run.last.reason, frame.reason);
}

TEST(TakedownFlowTest, AVictimPushedAwayBreaksItWhenTheOptionsAsk) {
    TakedownFlowOptions options;
    options.sync.breakDistance = 0.5F;
    Running run = Start(PlanarPose{{0.0F, 0.0F, 2.0F}, 0.0F}, options);
    for (int i = 0; i < 200 && run.flow->State() == FlowState::Approaching; ++i) {
        Step(run, 0.05);
    }
    ASSERT_EQ(run.flow->State(), FlowState::Playing);
    run.now += 0.1;
    const FlowFrame frame = run.flow->Update(run.now, run.attacker, PlanarPose{{kVictim.position.x + 3.0F, 0.0F, kVictim.position.z}, 0.0F});
    EXPECT_EQ(frame.state, FlowState::Interrupted);
    EXPECT_NE(frame.reason.find("pushed"), std::string::npos);
}

} // namespace
} // namespace AE::PoseDrive
