// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "posedrive_role_player.h"

#include <cmath>
#include <map>
#include <memory>
#include <string>

#include <gtest/gtest.h>

namespace AE::PoseDrive {
namespace {

constexpr ClipGuid kTakeClip = 42U;

std::unique_ptr<InteractionLibrary> MakeLibrary() {
    InteractionSet set;
    set.id = "greeting";
    set.roles = {InteractionRole{"giver", "give", PlanarPose{}, {}}, InteractionRole{"taker", "take", PlanarPose{}, {}}};
    auto library = std::make_unique<InteractionLibrary>();
    EXPECT_EQ(library->Set(set), "");
    return library;
}

ClipGuid ClipOf(const std::string& id) {
    if (id == "give") {
        return 41U;
    }
    return id == "take" ? kTakeClip : 0U;
}

RoleSettings MakeSettings() {
    RoleSettings settings;
    settings.set = "greeting";
    settings.role = "taker";
    return settings;
}

struct Numbers final {
    std::map<std::string, double> values;
    RoleInput Input(const bool playing = false, const ClipGuid clip = 0U, const double time = 0.0) const {
        RoleInput input;
        input.playing = playing;
        input.playingClip = clip;
        input.playingTimeSeconds = time;
        input.numberParameter = [this](const std::string& name, double& value) {
            const auto found = values.find(name);
            if (found == values.end()) {
                return false;
            }
            value = found->second;
            return true;
        };
        return input;
    }
};

TEST(RolePlayerTest, ValidationNamesWhatCannotWork) {
    const std::unique_ptr<InteractionLibrary> holder = MakeLibrary();
    const InteractionLibrary& library = *holder;
    EXPECT_EQ(ValidateRoleSettings(MakeSettings(), library, ClipOf), "");
    const auto problem = [&](const auto& change) {
        RoleSettings settings = MakeSettings();
        change(settings);
        return ValidateRoleSettings(settings, library, ClipOf);
    };
    EXPECT_NE(problem([](RoleSettings& s) { s.set.clear(); }).find("no interaction set"), std::string::npos);
    EXPECT_NE(problem([](RoleSettings& s) { s.set = "other"; }).find("not in the project"), std::string::npos);
    EXPECT_NE(problem([](RoleSettings& s) { s.role = "bystander"; }).find("no role"), std::string::npos);
    EXPECT_NE(problem([](RoleSettings& s) { s.parameters.clear(); }).find("number names"), std::string::npos);
    EXPECT_NE(problem([](RoleSettings& s) { s.parameters = "bad\nname"; }).find("number names"), std::string::npos);
    EXPECT_NE(problem([](RoleSettings& s) { s.driftSeconds = 0.0F; }).find("drift"), std::string::npos);
    EXPECT_NE(problem([](RoleSettings& s) { s.fadeSeconds = -1.0F; }).find("fade"), std::string::npos);
    EXPECT_NE(ValidateRoleSettings(MakeSettings(), library, [](const std::string&) { return ClipGuid{0U}; }).find("not in the animation library"),
              std::string::npos);
    EXPECT_NE(ValidateRoleSettings(MakeSettings(), library, ClipByName{}).find("not in the animation library"), std::string::npos);
}

TEST(RolePlayerTest, WaitsWhileThePairIsOffOrTheNumbersAreMissing) {
    RolePlayer player(MakeSettings(), kTakeClip);
    Numbers numbers;
    EXPECT_FALSE(player.Step(numbers.Input()).has_value());
    EXPECT_NE(player.Explain().find("no number interaction.active"), std::string::npos) << player.Explain();
    numbers.values["interaction.active"] = 0.0;
    EXPECT_FALSE(player.Step(numbers.Input()).has_value());
    EXPECT_NE(player.Explain().find("not on"), std::string::npos) << player.Explain();
    numbers.values["interaction.active"] = std::nan("");
    EXPECT_FALSE(player.Step(numbers.Input()).has_value()) << "a number that is not finite is the same as none";
}

TEST(RolePlayerTest, StartsTheClipWhereTheGameSaysAndKeepsItInStep) {
    RolePlayer player(MakeSettings(), kTakeClip);
    Numbers numbers;
    numbers.values = {{"interaction.active", 1.0}, {"interaction.time", 0.8}};
    const std::optional<Playback> started = player.Step(numbers.Input());
    ASSERT_TRUE(started.has_value());
    EXPECT_EQ(started->clip, kTakeClip);
    EXPECT_DOUBLE_EQ(started->timeSeconds, 0.8);
    EXPECT_FLOAT_EQ(started->speed, 1.0F);
    EXPECT_FLOAT_EQ(started->fadeSeconds, 0.15F);
    EXPECT_FALSE(started->loop);
    EXPECT_FALSE(player.Step(numbers.Input(true, kTakeClip, 0.85)).has_value()) << "within the drift";
    EXPECT_NE(player.Explain().find("in step"), std::string::npos);
}

TEST(RolePlayerTest, PutsADriftedClipBackWithoutBlending) {
    RolePlayer player(MakeSettings(), kTakeClip);
    Numbers numbers;
    numbers.values = {{"interaction.active", 1.0}, {"interaction.time", 1.0}};
    const std::optional<Playback> back = player.Step(numbers.Input(true, kTakeClip, 0.5));
    ASSERT_TRUE(back.has_value());
    EXPECT_DOUBLE_EQ(back->timeSeconds, 1.0);
    EXPECT_FLOAT_EQ(back->fadeSeconds, 0.0F);
    EXPECT_NE(player.Explain().find("drifted"), std::string::npos);
}

TEST(RolePlayerTest, SwitchesToTheRoleClipWhenSomethingElseIsPlaying) {
    RolePlayer player(MakeSettings(), kTakeClip);
    Numbers numbers;
    numbers.values = {{"interaction.active", 1.0}, {"interaction.time", 0.0}};
    const std::optional<Playback> started = player.Step(numbers.Input(true, 7U, 3.0));
    ASSERT_TRUE(started.has_value());
    EXPECT_EQ(started->clip, kTakeClip);
    EXPECT_GT(started->fadeSeconds, 0.0F);
}

TEST(RolePlayerTest, FollowsTheRateAndClampsIt) {
    RolePlayer player(MakeSettings(), kTakeClip);
    Numbers numbers;
    numbers.values = {{"interaction.active", 1.0}, {"interaction.time", 0.5}, {"interaction.rate", 1.1}};
    const std::optional<Playback> started = player.Step(numbers.Input());
    ASSERT_TRUE(started.has_value());
    EXPECT_FLOAT_EQ(started->speed, 1.1F);
    EXPECT_FALSE(player.Step(numbers.Input(true, kTakeClip, 0.5)).has_value());
    numbers.values["interaction.rate"] = 0.9;
    const std::optional<Playback> slower = player.Step(numbers.Input(true, kTakeClip, 0.5));
    ASSERT_TRUE(slower.has_value());
    EXPECT_FLOAT_EQ(slower->speed, 0.9F);
    EXPECT_DOUBLE_EQ(slower->timeSeconds, 0.5) << "a rate change carries on from where the clip is";
    numbers.values["interaction.rate"] = 100.0;
    const std::optional<Playback> clamped = player.Step(numbers.Input(true, kTakeClip, 0.5));
    ASSERT_TRUE(clamped.has_value());
    EXPECT_FLOAT_EQ(clamped->speed, 4.0F);
}

TEST(RolePlayerTest, WithoutATimeTheClipStartsAtZeroAndIsNotCorrected) {
    RolePlayer player(MakeSettings(), kTakeClip);
    Numbers numbers;
    numbers.values = {{"interaction.active", 1.0}};
    const std::optional<Playback> started = player.Step(numbers.Input());
    ASSERT_TRUE(started.has_value());
    EXPECT_DOUBLE_EQ(started->timeSeconds, 0.0);
    EXPECT_FALSE(player.Step(numbers.Input(true, kTakeClip, 5.0)).has_value());
}

TEST(RolePlayerTest, TheParameterNamesFollowTheSetting) {
    RoleSettings settings = MakeSettings();
    settings.parameters = "hand";
    RolePlayer player(settings, kTakeClip);
    Numbers numbers;
    numbers.values = {{"interaction.active", 1.0}};
    EXPECT_FALSE(player.Step(numbers.Input()).has_value());
    numbers.values = {{"hand.active", 1.0}, {"hand.time", 2.0}};
    const std::optional<Playback> started = player.Step(numbers.Input());
    ASSERT_TRUE(started.has_value());
    EXPECT_DOUBLE_EQ(started->timeSeconds, 2.0);
}

std::unique_ptr<TakedownLibrary> MakeTakedowns() {
    TakedownSet set;
    set.id = "silent";
    TakedownRow row;
    row.id = "front";
    row.attacker = "actor";
    row.victim = "target";
    row.pair.id = "front";
    row.pair.leader = "actor";
    row.pair.roles = {InteractionRole{"actor", "give", PlanarPose{}, {}}, InteractionRole{"target", "take", PlanarPose{}, {}}};
    set.rows = {row};
    auto library = std::make_unique<TakedownLibrary>();
    EXPECT_EQ(library->Set(set), "");
    return library;
}

TEST(TakedownRoleTest, EachSideGetsTheClipOfItsRoleInTheRow) {
    const std::unique_ptr<TakedownLibrary> library = MakeTakedowns();
    TakedownRoleSettings settings;
    settings.set = "silent";
    settings.row = "front";
    settings.side = "victim";
    ResolvedRole victim = ResolveTakedownRole(settings, *library, ClipOf);
    EXPECT_EQ(victim.problem, "");
    EXPECT_EQ(victim.clip, kTakeClip);
    EXPECT_EQ(victim.settings.parameters, "takedown");
    settings.side = "attacker";
    EXPECT_EQ(ResolveTakedownRole(settings, *library, ClipOf).clip, 41U);
    // The resolved role drives a player like any other.
    RolePlayer player(victim.settings, victim.clip);
    Numbers numbers;
    numbers.values = {{"takedown.active", 1.0}, {"takedown.time", 0.4}};
    const std::optional<Playback> started = player.Step(numbers.Input());
    ASSERT_TRUE(started.has_value());
    EXPECT_EQ(started->clip, kTakeClip);
    EXPECT_NE(player.Explain().find("silent/front"), std::string::npos) << player.Explain();
}

TEST(TakedownRoleTest, NamesWhatCannotWork) {
    const std::unique_ptr<TakedownLibrary> library = MakeTakedowns();
    const auto problem = [&](const auto& change) {
        TakedownRoleSettings settings;
        settings.set = "silent";
        settings.row = "front";
        settings.side = "victim";
        change(settings);
        return ResolveTakedownRole(settings, *library, ClipOf).problem;
    };
    EXPECT_NE(problem([](TakedownRoleSettings& s) { s.set.clear(); }).find("no interaction set"), std::string::npos);
    EXPECT_NE(problem([](TakedownRoleSettings& s) { s.set = "other"; }).find("not in the project"), std::string::npos);
    EXPECT_NE(problem([](TakedownRoleSettings& s) { s.row = "rear"; }).find("no row"), std::string::npos);
    EXPECT_NE(problem([](TakedownRoleSettings& s) { s.side = "bystander"; }).find("side must be"), std::string::npos);
    EXPECT_NE(problem([](TakedownRoleSettings& s) { s.parameters.clear(); }).find("number names"), std::string::npos);
    EXPECT_NE(problem([](TakedownRoleSettings& s) { s.driftSeconds = 0.0F; }).find("drift"), std::string::npos);
    EXPECT_NE(problem([](TakedownRoleSettings& s) { s.fadeSeconds = 11.0F; }).find("fade"), std::string::npos);
    EXPECT_NE(ResolveTakedownRole(TakedownRoleSettings{"silent", "front", "victim", "takedown", 0.12F, 0.15F}, *library, ClipByName{}).problem.find("not in the animation library"),
              std::string::npos);
}

} // namespace
TEST(RolePlayerTest, TheGraphsRoleNumberPicksTheClip) {
    const std::unique_ptr<InteractionLibrary> holder = MakeLibrary();
    const InteractionSet& set = *holder->Find("greeting");
    Numbers numbers;
    const auto pick = [&](std::string& note) { return PickInteractionClip(set, "interaction", ClipOf, numbers.Input().numberParameter, note); };
    std::string note;
    EXPECT_EQ(pick(note), 0U);
    EXPECT_NE(note.find("interaction.role"), std::string::npos) << note;
    numbers.values["interaction.role"] = 1.0;
    EXPECT_EQ(pick(note), kTakeClip);
    numbers.values["interaction.role"] = 0.0;
    EXPECT_EQ(pick(note), 41U);
    numbers.values["interaction.role"] = 2.0;
    note.clear();
    EXPECT_EQ(pick(note), 0U);
    EXPECT_NE(note.find("2 roles"), std::string::npos) << note;
}

TEST(RolePlayerTest, AnInteractionNodeNamesWhatCannotWork) {
    InteractionSet set = *MakeLibrary()->Find("greeting");
    set.library = "Animations/moves.acast";
    InteractionLibrary library;
    ASSERT_EQ(library.Set(set), "");
    RoleSettings settings;
    EXPECT_NE(ValidateInteractionNode(settings, library, ClipOf).find("no interaction is chosen"), std::string::npos);
    settings.set = "other";
    EXPECT_NE(ValidateInteractionNode(settings, library, ClipOf).find("not in the project"), std::string::npos);
    settings.set = "greeting";
    EXPECT_EQ(ValidateInteractionNode(settings, library, ClipOf), "");
    const ClipByName missing = [](const std::string& id) { return id == "give" ? ClipGuid{41U} : ClipGuid{0U}; };
    EXPECT_NE(ValidateInteractionNode(settings, library, missing).find("not in the animation library"), std::string::npos);
    InteractionSet bare = set;
    bare.library.clear();
    bare.id = "bare";
    ASSERT_EQ(library.Set(bare), "");
    settings.set = "bare";
    EXPECT_NE(ValidateInteractionNode(settings, library, ClipOf).find("no animation library"), std::string::npos);
}

TEST(TakedownRoleTest, TheGraphsNumbersPickTheClip) {
    const std::unique_ptr<TakedownLibrary> library = MakeTakedowns();
    const TakedownSet& set = *library->Find("silent");
    Numbers numbers;
    const auto pick = [&](std::string& note) { return PickTakedownClip(set, "takedown", ClipOf, numbers.Input().numberParameter, note); };
    std::string note;
    EXPECT_EQ(pick(note), 0U);
    EXPECT_NE(note.find("takedown.side"), std::string::npos) << note;
    numbers.values["takedown.side"] = 1.0;
    note.clear();
    EXPECT_EQ(pick(note), kTakeClip) << "a set of one row needs no row number";
    numbers.values["takedown.side"] = 0.0;
    EXPECT_EQ(pick(note), 41U);
    numbers.values["takedown.row"] = 0.0;
    EXPECT_EQ(pick(note), 41U);
    numbers.values["takedown.row"] = 3.0;
    note.clear();
    EXPECT_EQ(pick(note), 0U);
    EXPECT_NE(note.find("takedown.row"), std::string::npos) << note;
    numbers.values["takedown.row"] = 0.0;
    numbers.values["takedown.side"] = 2.0;
    note.clear();
    EXPECT_EQ(pick(note), 0U);
    EXPECT_NE(note.find("takedown.side"), std::string::npos) << note;
}

TEST(TakedownRoleTest, ASelectedDirectedVariantKeepsSessionIndicesAndUsesTheSameRolePlayer) {
    TakedownSet set = *MakeTakedowns()->Find("silent");
    TakedownRow other = set.rows.front();
    other.id = other.pair.id = "alternate";
    set.rows.push_back(other);
    RoleSettings settings;
    settings.set = set.id;
    settings.parameters = "session";
    RolePlayer player(settings, [&](const NumberByName& number, std::string& note) {
        return PickTakedownClip(set, settings.parameters, ClipOf, number, note, "alternate");
    });
    Numbers numbers;
    numbers.values = {{"session.active", 1.0}, {"session.row", 0.0}, {"session.side", 1.0}, {"session.time", 0.4}};
    EXPECT_FALSE(player.Step(numbers.Input()).has_value());
    EXPECT_NE(player.Explain().find("another Interaction variant"), std::string::npos);
    numbers.values["session.row"] = 1.0;
    const auto recipient = player.Step(numbers.Input());
    ASSERT_TRUE(recipient.has_value());
    EXPECT_EQ(recipient->clip, kTakeClip);
    EXPECT_DOUBLE_EQ(recipient->timeSeconds, 0.4);
    numbers.values["session.side"] = 0.0;
    const auto initiator = player.Step(numbers.Input());
    ASSERT_TRUE(initiator.has_value());
    EXPECT_EQ(initiator->clip, 41U);
    numbers.values.erase("session.row");
    EXPECT_FALSE(player.Step(numbers.Input()).has_value());
}

TEST(TakedownRoleTest, ANodeNamesWhatCannotWork) {
    const std::unique_ptr<TakedownLibrary> library = MakeTakedowns();
    const auto problem = [&](const std::string& set, const ClipByName& clips) {
        TakedownRoleSettings settings;
        settings.set = set;
        return ValidateTakedownNode(settings, *library, clips);
    };
    EXPECT_NE(problem("", ClipOf).find("no interaction is chosen"), std::string::npos);
    EXPECT_NE(problem("other", ClipOf).find("not in the project"), std::string::npos);
    EXPECT_NE(problem("silent", ClipOf).find("no animation library"), std::string::npos) << "the set names none";
}

TEST(TakedownRoleTest, ANodeWithALibraryChecksEveryClip) {
    TakedownSet set = *MakeTakedowns()->Find("silent");
    set.library = "Animations/moves.acast";
    TakedownLibrary library;
    ASSERT_EQ(library.Set(set), "");
    TakedownRoleSettings settings;
    settings.set = "silent";
    EXPECT_EQ(ValidateTakedownNode(settings, library, ClipOf), "");
    const ClipByName missing = [](const std::string& id) { return id == "give" ? ClipGuid{41U} : ClipGuid{0U}; };
    EXPECT_NE(ValidateTakedownNode(settings, library, missing).find("not in the animation library"), std::string::npos);
}

} // namespace AE::PoseDrive
