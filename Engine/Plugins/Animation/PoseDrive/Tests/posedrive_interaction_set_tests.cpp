// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "posedrive_interaction_set.h"

#include <cmath>
#include <string>

#include <gtest/gtest.h>

namespace AE::PoseDrive {
namespace {

TraversalCondition Range(const std::string& name, const double min, const double max) {
    TraversalCondition condition;
    condition.name = name;
    condition.hasMin = condition.hasMax = true;
    condition.min = min;
    condition.max = max;
    return condition;
}

InteractionSet MakeSet() {
    InteractionSet set;
    set.id = "greeting";
    set.leader = "giver";
    set.roles = {InteractionRole{"giver", "give-a", PlanarPose{{0.0F, 0.0F, 0.6F}, 0.0F}, {InteractionContact{"hand", {0.3F, 1.1F, 0.7F}}}},
                 InteractionRole{"taker", "take-a", PlanarPose{{0.0F, 0.0F, -0.6F}, 3.14159F}, {InteractionContact{"hand", {-0.3F, 1.1F, 0.7F}}}}};
    set.links = {ContactLink{"giver", "hand", "taker", "hand", 2.0F}};
    set.start = {Range("partner.distance", 0.5, 2.5), Range("partner.bearing", -0.6, 0.6)};
    set.correction = CorrectionWindow{0.1F, 0.7F};
    return set;
}

TEST(InteractionSetTest, AGoodSetIsValidAndRoundTripsThroughJson) {
    const InteractionSet set = MakeSet();
    ASSERT_EQ(ValidateInteractionSet(set), "");
    InteractionSet back;
    const InteractionResult result = ParseInteractionSet(WriteInteractionSetJson(set), back);
    ASSERT_TRUE(result.IsValid()) << result.field << ": " << result.message;
    EXPECT_EQ(back, set);
}

TEST(InteractionSetTest, TheLibraryIsSavedWithTheSetAndCheckedForASafePath) {
    InteractionSet set = MakeSet();
    set.library = "Animations/moves.asset";
    ASSERT_EQ(ValidateInteractionSet(set), "");
    InteractionSet back;
    ASSERT_TRUE(ParseInteractionSet(WriteInteractionSetJson(set), back).IsValid());
    EXPECT_EQ(back.library, set.library);
    EXPECT_EQ(WriteInteractionSetJson(MakeSet()).find("library"), std::string::npos) << "none is not written";
    EXPECT_EQ(LibraryPathProblem(""), "");
    EXPECT_EQ(LibraryPathProblem("Animations/moves.acast"), "");  // existing projects retain their file paths
    EXPECT_NE(LibraryPathProblem("Animations/moves.aeanimlib"), "");
    EXPECT_NE(LibraryPathProblem("/abs/moves.asset"), "");
    EXPECT_NE(LibraryPathProblem("a/../moves.asset"), "");
    EXPECT_NE(LibraryPathProblem("Animations/moves.json"), "");
    set.library = "../x.asset";
    EXPECT_NE(ValidateInteractionSet(set), "");
}

TEST(InteractionSetTest, OptionalPartsHaveSaneDefaults) {
    const std::string json = R"({"schemaVersion":1,"id":"x","roles":[
        {"id":"a","clip":"ca"},{"id":"b","clip":"cb"}]})";
    InteractionSet set;
    const InteractionResult result = ParseInteractionSet(json, set);
    ASSERT_TRUE(result.IsValid()) << result.message;
    EXPECT_TRUE(set.links.empty());
    EXPECT_TRUE(set.start.empty());
    EXPECT_EQ(set.correction, (CorrectionWindow{0.0F, 1.0F}));
    EXPECT_EQ(LeaderOf(set).id, "a") << "no leader named: the first role";
    EXPECT_EQ(set.roles[0].anchor.yaw, 0.0F);
}

TEST(InteractionSetTest, TheLeaderIsTheNamedRole) {
    const InteractionSet set = MakeSet();
    EXPECT_EQ(LeaderOf(set).id, "giver");
    InteractionSet other = MakeSet();
    other.leader = "taker";
    EXPECT_EQ(LeaderOf(other).id, "taker");
    EXPECT_NE(FindRole(set, "taker"), nullptr);
    EXPECT_EQ(FindRole(set, "nobody"), nullptr);
    EXPECT_NE(FindContact(set.roles[0], "hand"), nullptr);
    EXPECT_EQ(FindContact(set.roles[0], "foot"), nullptr);
}

TEST(InteractionSetTest, ValidationRefusesWhatCannotWork) {
    const auto problem = [](const auto& change) {
        InteractionSet set = MakeSet();
        change(set);
        return ValidateInteractionSet(set);
    };
    EXPECT_NE(problem([](InteractionSet& s) { s.id = "bad id"; }).find("id"), std::string::npos);
    EXPECT_NE(problem([](InteractionSet& s) { s.roles.pop_back(); }).find("roles"), std::string::npos) << "one role is no interaction";
    EXPECT_NE(problem([](InteractionSet& s) { s.roles.resize(9U, s.roles[0]); }).find("roles"), std::string::npos);
    EXPECT_NE(problem([](InteractionSet& s) { s.roles[1].id = "giver"; }).find("used twice"), std::string::npos);
    EXPECT_NE(problem([](InteractionSet& s) { s.roles[0].clip.clear(); }).find("clip"), std::string::npos);
    EXPECT_NE(problem([](InteractionSet& s) { s.roles[0].clip = "bad\nclip"; }).find("clip"), std::string::npos);
    EXPECT_NE(problem([](InteractionSet& s) { s.roles[0].anchor.yaw = std::nanf(""); }).find("anchor"), std::string::npos);
    EXPECT_NE(problem([](InteractionSet& s) { s.roles[0].anchor.position.x = 1.0e6F; }).find("anchor"), std::string::npos);
    EXPECT_NE(problem([](InteractionSet& s) { s.roles[0].contacts.push_back(s.roles[0].contacts[0]); }).find("used twice"), std::string::npos);
    EXPECT_NE(problem([](InteractionSet& s) { s.roles[0].contacts[0].position.y = std::nanf(""); }).find("position"), std::string::npos);
    EXPECT_NE(problem([](InteractionSet& s) { s.leader = "ghost"; }).find("leader"), std::string::npos);
}

TEST(InteractionSetTest, LinksMustJoinContactsThatExistOnDifferentRoles) {
    const auto problem = [](const auto& change) {
        InteractionSet set = MakeSet();
        change(set);
        return ValidateInteractionSet(set);
    };
    EXPECT_NE(problem([](InteractionSet& s) { s.links[0].toRole = "ghost"; }).find("not a role"), std::string::npos);
    EXPECT_NE(problem([](InteractionSet& s) { s.links[0].toRole = "giver"; }).find("two different roles"), std::string::npos);
    EXPECT_NE(problem([](InteractionSet& s) { s.links[0].fromContact = "foot"; }).find("no contact"), std::string::npos);
    EXPECT_NE(problem([](InteractionSet& s) { s.links[0].weight = 0.0F; }).find("weight"), std::string::npos);
    EXPECT_NE(problem([](InteractionSet& s) { s.links[0].weight = 5000.0F; }).find("weight"), std::string::npos);
    EXPECT_NE(problem([](InteractionSet& s) { s.links.push_back(s.links[0]); }).find("repeats"), std::string::npos);
}

TEST(InteractionSetTest, StartConditionsAreWellFormedAndPartnerNamesExist) {
    const auto problem = [](const auto& change) {
        InteractionSet set = MakeSet();
        change(set);
        return ValidateInteractionSet(set);
    };
    EXPECT_NE(problem([](InteractionSet& s) { s.start[0].name = "partner.mood"; }).find("not a partner number"), std::string::npos);
    EXPECT_NE(problem([](InteractionSet& s) { s.start[0].hasMin = s.start[0].hasMax = false; }).find("min, a max"), std::string::npos);
    EXPECT_NE(problem([](InteractionSet& s) { s.start[0].min = 9.0; }).find("min is above max"), std::string::npos);
    EXPECT_NE(problem([](InteractionSet& s) { s.start[0].max = std::nan(""); }).find("finite"), std::string::npos);
    EXPECT_EQ(problem([](InteractionSet& s) { s.start.push_back(Range("alert", 1.0, 1.0)); }), "") << "any graph number may be read";
    EXPECT_TRUE(IsPartnerName("partner.facing"));
    EXPECT_TRUE(IsPartnerName("partner.angle"));
    EXPECT_TRUE(IsPartnerName("partner.turn"));
    EXPECT_FALSE(IsPartnerName("partner."));
}

TEST(InteractionSetTest, TheCorrectionWindowStaysInsideTheClip) {
    const auto problem = [](const float from, const float to) {
        InteractionSet set = MakeSet();
        set.correction = CorrectionWindow{from, to};
        return ValidateInteractionSet(set);
    };
    EXPECT_EQ(problem(0.0F, 1.0F), "");
    EXPECT_EQ(problem(0.5F, 0.5F), "");
    EXPECT_NE(problem(-0.1F, 0.5F), "");
    EXPECT_NE(problem(0.2F, 1.2F), "");
    EXPECT_NE(problem(0.8F, 0.2F), "");
    EXPECT_NE(problem(std::nanf(""), 0.2F), "");
}

TEST(InteractionSetTest, ParsingIsStrictAndNamesTheField) {
    InteractionSet out = MakeSet();
    const InteractionSet before = out;
    const auto parse = [&](const std::string& json) { return ParseInteractionSet(json, out); };
    EXPECT_EQ(parse("nope").code, InteractionCode::ParseError);
    EXPECT_EQ(parse("[]").code, InteractionCode::WrongType);
    EXPECT_EQ(parse(R"({"id":"x","roles":[]})").code, InteractionCode::MissingField);
    EXPECT_EQ(parse(R"({"schemaVersion":2,"id":"x","roles":[]})").code, InteractionCode::OutOfRange);
    EXPECT_EQ(parse(R"({"schemaVersion":1,"id":"x","roles":[],"extra":1})").code, InteractionCode::UnknownField);
    const InteractionResult unknown = parse(R"({"schemaVersion":1,"id":"x","roles":[{"id":"a","clip":"c","mood":"happy"},{"id":"b","clip":"c"}]})");
    EXPECT_EQ(unknown.code, InteractionCode::UnknownField);
    EXPECT_EQ(unknown.field, "roles[0].mood");
    const InteractionResult shortPoint =
        parse(R"({"schemaVersion":1,"id":"x","roles":[{"id":"a","clip":"c","anchor":{"position":[1,2]}},{"id":"b","clip":"c"}]})");
    EXPECT_EQ(shortPoint.code, InteractionCode::OutOfRange);
    EXPECT_EQ(shortPoint.field, "roles[0].anchor.position");
    EXPECT_EQ(parse(R"({"schemaVersion":1,"id":"x","roles":[{"id":"a","clip":"c","contacts":[{"id":"h","position":["a",0,0]}]},{"id":"b","clip":"c"}]})").code,
              InteractionCode::WrongType);
    EXPECT_EQ(parse(R"({"schemaVersion":1,"id":"x","roles":[{"id":"a","clip":"c"},{"id":"b","clip":"c"}],"links":[{"fromRole":"a","fromContact":"h","toRole":"b","toContact":"h"}]})").code,
              InteractionCode::Invalid) << "a link to a contact nobody has";
    EXPECT_EQ(out, before) << "a refused file leaves the output alone";
    EXPECT_EQ(parse(std::string(kMaximumInteractionFileBytes + 1U, ' ')).code, InteractionCode::FileTooLarge);
}

} // namespace
} // namespace AE::PoseDrive
