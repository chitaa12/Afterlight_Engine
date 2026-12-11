// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "posedrive_fake_character_world.h"
#include <nlohmann/json.hpp>
#include "posedrive_takedown_commands.h"
#include "posedrive_takedown_recorder.h"
#include "posedrive_takedown_replay.h"
#include "posedrive_takedown_sessions.h"

#include <algorithm>
#include <string>

#include <gtest/gtest.h>

namespace AE::PoseDrive {
namespace {

std::shared_ptr<const TakedownSet> MakeSet(const float anchorZ = 1.0F) {
    auto set = std::make_shared<TakedownSet>();
    set->id = "silent";
    TakedownRow row;
    row.id = "far";
    row.attacker = "actor";
    row.victim = "target";
    row.pair.id = "far";
    row.pair.leader = "actor";
    row.pair.roles = {InteractionRole{"actor", "strike", PlanarPose{{0.0F, 0.0F, anchorZ}, 0.0F}, {}},
                      InteractionRole{"target", "fall", PlanarPose{}, {}}};
    row.anchor = AnchorSide::Victim;
    row.toleranceGround = 0.2F;
    row.toleranceTurn = 0.3F;
    set->rows = {row};
    return set;
}

struct Rig final {
    std::shared_ptr<FakeCharacterWorld> world = std::make_shared<FakeCharacterWorld>();
    std::unique_ptr<TakedownSessions> sessions;
    explicit Rig(const bool record = true) {
        world->poses["ann"] = PlanarPose{{0.0F, 0.0F, 0.0F}, 0.0F};
        world->poses["bo"] = PlanarPose{{0.0F, 0.0F, 6.0F}, 0.0F};
        SessionDependencies deps;
        deps.findSet = [](const std::string& id) -> std::shared_ptr<const TakedownSet> { return id == "silent" ? MakeSet() : nullptr; };
        deps.clipDuration = [](const std::string& clip, double& seconds) {
            seconds = clip == "strike" ? 1.0 : 1.5;
            return clip == "strike" || clip == "fall";
        };
        deps.world = world;
        deps.record = record;
        sessions = std::make_unique<TakedownSessions>(deps);
    }
    void Run(const double seconds) {
        for (double t = 0.0; t < seconds; t += 0.05) {
            world->Advance(0.05);
            sessions->Update(0.05);
        }
    }
};

TEST(TakedownReplayTest, ARunThatEndedReplaysToTheSameCallsAndTheSameEnd) {
    Rig rig;
    const SessionStart start = rig.sessions->Start({"silent", "far", "ann", "bo"});
    ASSERT_NE(start.id, 0U);
    rig.Run(15.0);
    const auto recording = rig.sessions->Recording(start.id);
    ASSERT_NE(recording, nullptr);
    EXPECT_FALSE(recording->truncated);
    EXPECT_EQ(recording->row, "far");
    EXPECT_FALSE(recording->events.empty());
    const ReplayResult replay = ReplayTakedown(MakeSet(), *recording);
    EXPECT_TRUE(replay.matched) << replay.divergence;
    EXPECT_TRUE(replay.finished);
    EXPECT_EQ(replay.state, FlowState::Finished);
    EXPECT_GT(replay.frames, 10U);
}

TEST(TakedownReplayTest, AnInterruptionIsPartOfTheRecordingAndReplaysAtTheSameFrame) {
    Rig rig;
    const SessionStart start = rig.sessions->Start({"silent", "far", "ann", "bo"});
    rig.Run(0.3);
    ASSERT_TRUE(rig.sessions->Interrupt(start.id, "alarm"));
    rig.Run(0.3);
    const auto recording = rig.sessions->Recording(start.id);
    ASSERT_NE(recording, nullptr);
    const ReplayResult replay = ReplayTakedown(MakeSet(), *recording);
    EXPECT_TRUE(replay.matched) << replay.divergence;
    EXPECT_EQ(replay.state, FlowState::Interrupted);
    EXPECT_EQ(replay.reason, "alarm");
}

TEST(TakedownReplayTest, ChangedCodeOrDataIsFoundAtTheFirstCallThatDiffers) {
    Rig rig;
    const SessionStart start = rig.sessions->Start({"silent", "far", "ann", "bo"});
    rig.Run(15.0);
    const auto recording = rig.sessions->Recording(start.id);
    ASSERT_NE(recording, nullptr);
    const ReplayResult changed = ReplayTakedown(MakeSet(2.0F), *recording);
    EXPECT_FALSE(changed.matched);
    EXPECT_NE(changed.divergence.find("place"), std::string::npos) << changed.divergence;
    EXPECT_LT(changed.eventIndex, recording->events.size());

    TakedownRecording broken = *recording;
    for (RecordedEvent& event : broken.events) {
        if (event.call == RecordedCall::PlayClip) {
            event.clip = "other";
            break;
        }
    }
    const ReplayResult otherClip = ReplayTakedown(MakeSet(), broken);
    EXPECT_FALSE(otherClip.matched);
    EXPECT_NE(otherClip.divergence.find("other"), std::string::npos) << otherClip.divergence;

    TakedownRecording extra = *recording;
    extra.events.push_back(RecordedEvent{RecordedCall::Place, "ann"});
    const ReplayResult more = ReplayTakedown(MakeSet(), extra);
    EXPECT_FALSE(more.matched) << "a call that was recorded and never made";
}

TEST(TakedownReplayTest, WhatCannotBeReplayedIsRefusedWithAReason) {
    TakedownRecording recording;
    recording.set = "silent";
    recording.row = "far";
    recording.attacker = "ann";
    recording.victim = "bo";
    EXPECT_NE(ReplayTakedown(nullptr, recording).divergence.find("no takedown set"), std::string::npos);
    recording.row = "gone";
    EXPECT_NE(ReplayTakedown(MakeSet(), recording).divergence.find("no row"), std::string::npos);
    recording.truncated = true;
    EXPECT_NE(ReplayTakedown(MakeSet(), recording).divergence.find("cut short"), std::string::npos);
}

TEST(TakedownReplayTest, ARecordingIsBoundedAndSaysWhenItWasCutShort) {
    TakedownRecording recording;
    for (std::size_t i = 0U; i < TakedownRecording::kMaximumEvents + 5U; ++i) {
        RecordingWorld::Note(recording, RecordedEvent{});
    }
    EXPECT_EQ(recording.events.size(), TakedownRecording::kMaximumEvents);
    EXPECT_TRUE(recording.truncated);
}

TEST(TakedownReplayTest, RecordingCanBeSwitchedOff) {
    Rig rig(false);
    const SessionStart start = rig.sessions->Start({"silent", "far", "ann", "bo"});
    rig.Run(15.0);
    EXPECT_EQ(rig.sessions->Recording(start.id), nullptr);
}

TEST(TakedownReplayTest, TheRecordingSurvivesItsJsonAndIsReadStrictly) {
    Rig rig;
    const SessionStart start = rig.sessions->Start({"silent", "far", "ann", "bo"});
    rig.Run(15.0);
    const auto recording = rig.sessions->Recording(start.id);
    ASSERT_NE(recording, nullptr);
    const std::string text = WriteTakedownRecordingJson(*recording);
    TakedownRecording back;
    const RecordingParse parsed = ParseTakedownRecording(text, back);
    ASSERT_TRUE(parsed.ok) << parsed.message;
    EXPECT_EQ(back.events.size(), recording->events.size());
    EXPECT_EQ(back.durations, recording->durations);
    EXPECT_TRUE(ReplayTakedown(MakeSet(), back).matched) << "the replay of the text is the replay of the run";

    const auto refused = [&](const std::string& json) {
        TakedownRecording out;
        out.row = "untouched";
        const bool ok = ParseTakedownRecording(json, out).ok;
        if (!ok) {
            EXPECT_EQ(out.row, "untouched");
        }
        return !ok;
    };
    const std::string head = R"({"schemaVersion":1,"set":"s","row":"r","attacker":"a","victim":"v","startClock":0,"truncated":false,"durations":{},)";
    EXPECT_FALSE(refused(head + R"("events":[["tick",0.05]]})"));
    EXPECT_TRUE(refused(head + R"("events":[["dance",1]]})")) << "unknown call";
    EXPECT_TRUE(refused(head + R"("events":[["tick"]]})")) << "missing member";
    EXPECT_TRUE(refused(head + R"("events":[["tick",0.05,1]]})")) << "extra member";
    EXPECT_TRUE(refused(head + R"("events":[["tick",null]]})")) << "not finite";
    EXPECT_TRUE(refused(head + R"("events":[["place","a",true,0,0,0]]})")) << "short place";
    EXPECT_TRUE(refused(R"({"schemaVersion":2,"set":"s"})"));
    EXPECT_TRUE(refused(R"([])"));
    EXPECT_TRUE(refused("not json"));
    EXPECT_TRUE(refused(head + R"("events":[],"more":1})")) << "unknown field";
    EXPECT_TRUE(refused(std::string(TakedownRecording::kMaximumBytes + 8192U, ' ')));
}

TEST(TakedownReplayTest, ExplainingTellsTheOrdersFrameByFrame) {
    Rig rig;
    rig.world->unplayable = "fall";
    const SessionStart start = rig.sessions->Start({"silent", "far", "ann", "bo"});
    rig.Run(15.0);
    const auto recording = rig.sessions->Recording(start.id);
    ASSERT_NE(recording, nullptr);
    const std::vector<std::string> lines = ExplainTakedown(*recording);
    ASSERT_GE(lines.size(), 3U);
    EXPECT_NE(lines.front().find("\"far\" of set \"silent\""), std::string::npos);
    const auto has = [&](const std::string& what) {
        return std::ranges::any_of(lines, [&](const std::string& line) { return line.find(what) != std::string::npos; });
    };
    EXPECT_TRUE(has("play \"strike\" on ann"));
    EXPECT_TRUE(has("play \"fall\" on bo")) << "the order is told";
    EXPECT_TRUE(has("(the world refused)")) << "and that the world said no";
    EXPECT_NE(lines.back().find("frames"), std::string::npos);
    EXPECT_LE(ExplainTakedown(*recording, 6U).size(), 6U + 1U);
}

TEST(TakedownReplayTest, TheCommandsHandTheRecordingAndItsExplanationToTheGame) {
    Rig rig;
    TakedownCommands commands(std::shared_ptr<TakedownSessions>(std::move(rig.sessions)), nullptr);
    const nlohmann::json started = nlohmann::json::parse(commands.Run("start", R"({"set":"silent","row":"far","attacker":"ann","victim":"bo","library":"x"})"));
    ASSERT_TRUE(started["ok"].get<bool>());
    const std::string id = std::to_string(started["id"].get<std::uint64_t>());
    const nlohmann::json missing = nlohmann::json::parse(commands.Run("recording", R"({"id":999})"));
    EXPECT_FALSE(missing["ok"].get<bool>());

    const nlohmann::json recording = nlohmann::json::parse(commands.Run("recording", R"({"id":)" + id + "}"));
    ASSERT_TRUE(recording["ok"].get<bool>());
    TakedownRecording parsed;
    EXPECT_TRUE(ParseTakedownRecording(recording["recording"].dump(), parsed).ok);
    EXPECT_EQ(parsed.row, "far");

    const nlohmann::json explain = nlohmann::json::parse(commands.Run("explain", R"({"id":)" + id + "}"));
    ASSERT_TRUE(explain["ok"].get<bool>());
    ASSERT_FALSE(explain["lines"].empty());
    EXPECT_TRUE(explain["lines"].front().get<std::string>().starts_with("takedown "));
    const nlohmann::json canonical = nlohmann::json::parse(commands.RunInteraction("explain", R"({"id":)" + id + "}"));
    ASSERT_TRUE(canonical["ok"].get<bool>());
    ASSERT_FALSE(canonical["lines"].empty());
    const std::string first = canonical["lines"].front().get<std::string>();
    EXPECT_TRUE(first.starts_with("interaction variant "));
    EXPECT_NE(first.find("initiator ann, recipient bo"), std::string::npos);
    EXPECT_FALSE(nlohmann::json::parse(commands.Run("explain", "{}"))["ok"].get<bool>()) << "the id is needed";
}

} // namespace
} // namespace AE::PoseDrive
