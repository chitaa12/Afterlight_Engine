// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "posedrive_fake_character_world.h"
#include "posedrive_takedown_commands.h"

#include <nlohmann/json.hpp>

#include <gtest/gtest.h>

namespace AE::PoseDrive {
namespace {

std::shared_ptr<const TakedownSet> MakeSet() {
    auto set = std::make_shared<TakedownSet>();
    set->id = "silent";
    TakedownRow row;
    row.id = "back";
    row.attacker = "actor";
    row.victim = "target";
    row.pair.id = "back";
    row.pair.leader = "actor";
    row.pair.roles = {InteractionRole{"actor", "strike", PlanarPose{{0.0F, 0.0F, 1.0F}, 0.0F}, {}},
                      InteractionRole{"target", "fall", PlanarPose{}, {}}};
    row.anchor = AnchorSide::Victim;
    row.toleranceGround = 0.2F;
    row.toleranceTurn = 0.3F;
    set->rows = {row};
    return set;
}

struct Rig final {
    std::shared_ptr<FakeCharacterWorld> world = std::make_shared<FakeCharacterWorld>();
    std::string prepared;
    std::string refuseLibrary;
    std::unique_ptr<TakedownCommands> commands;
    Rig() {
        world->poses["10"] = PlanarPose{{0.0F, 0.0F, 0.0F}, 0.0F};
        world->poses["11"] = PlanarPose{{0.0F, 0.0F, 3.0F}, 0.0F};
        SessionDependencies deps;
        deps.findSet = [](const std::string& id) -> std::shared_ptr<const TakedownSet> { return id == "silent" ? MakeSet() : nullptr; };
        deps.clipDuration = [](const std::string&, double& seconds) {
            seconds = 1.0;
            return true;
        };
        deps.world = world;
        commands = std::make_unique<TakedownCommands>(std::make_shared<TakedownSessions>(deps), [this](const std::string&, const std::string& library, const std::string&, const std::string&) {
            prepared = library;
            return library == refuseLibrary && !library.empty() ? std::string("no such library") : std::string();
        });
    }
    nlohmann::json Run(const std::string& command, const std::string& arguments) const {
        return nlohmann::json::parse(commands->Run(command, arguments));
    }
};

TEST(TakedownCommandsTest, TheLibraryMayBeLeftToTheTakedown) {
    Rig rig;
    const auto started = rig.Run("start", R"({"set":"silent","attacker":10,"victim":11})");
    ASSERT_TRUE(started["ok"].get<bool>()) << started.dump();
    EXPECT_EQ(rig.prepared, "") << "the takedown's own library is used";
}

TEST(TakedownCommandsTest, StartStateAndInterruptWorkThroughJson) {
    Rig rig;
    const auto started = rig.Run("start", R"({"set":"silent","attacker":10,"victim":"11","library":"Anims/Takedown.aelib"})");
    ASSERT_TRUE(started["ok"].get<bool>()) << started.dump();
    EXPECT_EQ(started["row"], "back");
    EXPECT_EQ(rig.prepared, "Anims/Takedown.aelib");
    const std::uint64_t id = started["id"].get<std::uint64_t>();
    EXPECT_EQ(rig.Run("state", "{}")["active"], 1);
    const auto state = rig.Run("state", "{\"id\":" + std::to_string(id) + "}");
    ASSERT_TRUE(state["ok"].get<bool>());
    EXPECT_EQ(state["attacker"], "10");
    EXPECT_EQ(state["victim"], "11");
    EXPECT_FALSE(state["finished"].get<bool>());
    EXPECT_TRUE(rig.Run("interrupt", "{\"id\":" + std::to_string(id) + ",\"reason\":\"alarm\"}")["ok"].get<bool>());
}

TEST(InteractionCommandsTest, CanonicalNamesUseTheExistingSessionWithoutDuplicatingIt) {
    Rig rig;
    const auto started = nlohmann::json::parse(rig.commands->RunInteraction("start",
        R"({"set":"silent","variant":"back","initiator":10,"recipient":11})"));
    ASSERT_TRUE(started["ok"].get<bool>()) << started.dump();
    EXPECT_EQ(started["variant"], "back");
    EXPECT_FALSE(started.contains("row"));
    EXPECT_EQ(rig.Run("state", "{}")["active"], 1) << "legacy alias sees the same session";
    const std::string query = "{\"id\":" + std::to_string(started["id"].get<std::uint64_t>()) + "}";
    const auto state = nlohmann::json::parse(rig.commands->RunInteraction("state", query));
    EXPECT_EQ(state["initiator"], "10");
    EXPECT_EQ(state["recipient"], "11");
    EXPECT_FALSE(state.contains("attacker"));
    EXPECT_TRUE(rig.Run("interrupt", query)["ok"].get<bool>());
}

TEST(TakedownCommandsTest, BadArgumentsAreAnsweredNotThrown) {
    Rig rig;
    const auto error = [&](const std::string& command, const std::string& arguments) {
        const auto answer = rig.Run(command, arguments);
        EXPECT_FALSE(answer["ok"].get<bool>()) << command << " " << arguments;
        return answer["error"].get<std::string>();
    };
    EXPECT_NE(error("start", "not json").find("JSON object"), std::string::npos);
    EXPECT_NE(error("start", "[]").find("JSON object"), std::string::npos);
    EXPECT_NE(error("start", R"({"attacker":10,"victim":11})").find("set"), std::string::npos);
    EXPECT_NE(error("start", R"({"set":"silent","victim":11})").find("attacker"), std::string::npos);
    EXPECT_NE(error("start", R"({"set":"silent","attacker":-3,"victim":11})").find("entity id"), std::string::npos);
    EXPECT_NE(error("start", R"({"set":"silent","attacker":1.5,"victim":11})").find("entity id"), std::string::npos);
    EXPECT_NE(error("start", R"({"set":3,"attacker":10,"victim":11})").find("text"), std::string::npos);
    EXPECT_NE(error("start", R"({"set":"nothing","attacker":10,"victim":11})").find("not in the project"), std::string::npos);
    EXPECT_NE(error("interrupt", "{}").find("id"), std::string::npos);
    EXPECT_NE(error("interrupt", R"({"id":99})").find("no takedown"), std::string::npos);
    EXPECT_NE(error("state", R"({"id":"x"})").find("id"), std::string::npos);
    EXPECT_NE(error("state", R"({"id":99})").find("no takedown"), std::string::npos);
    EXPECT_NE(error("dance", "{}").find("unknown command"), std::string::npos);
    EXPECT_NE(error("start", std::string(TakedownCommands::kMaximumArgumentBytes + 1U, ' ')).find("too large"), std::string::npos);
}

TEST(TakedownCommandsTest, ALibraryThatCannotBePreparedStopsTheStart) {
    Rig rig;
    rig.refuseLibrary = "Bad.aelib";
    const auto answer = rig.Run("start", R"({"set":"silent","attacker":10,"victim":11,"library":"Bad.aelib"})");
    EXPECT_FALSE(answer["ok"].get<bool>());
    EXPECT_EQ(answer["error"], "no such library");
    EXPECT_EQ(rig.Run("state", "{}")["active"], 0);
}

TEST(TakedownCommandsTest, WithoutSessionsEveryCommandSaysSo) {
    TakedownCommands commands(nullptr, {});
    EXPECT_NE(commands.Run("state", "{}").find("not set up"), std::string::npos);
    std::size_t count = 0U;
    EXPECT_NE(TakedownCommands::Names(count), nullptr);
    EXPECT_EQ(count, 5U);
}

} // namespace
} // namespace AE::PoseDrive
