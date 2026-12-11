// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "posedrive_takedown_document.h"

#include <algorithm>
#include <limits>
#include <map>
#include <string>

#include <gtest/gtest.h>

namespace AE::PoseDrive {
namespace {

struct MemoryFiles final {
    std::map<std::string, std::string> files;
    DocumentIo Io() {
        DocumentIo io;
        io.read = [this](const std::string& path, std::uint32_t kind) -> std::optional<std::string> {
            const auto found = files.find(path);
            if (found == files.end() || kind != kPoseTakedownKind) {
                return std::nullopt;
            }
            return found->second;
        };
        io.write = [this](const std::string& path, std::uint32_t kind, const std::string& payload) {
            if (kind != kPoseTakedownKind) {
                return false;
            }
            files[path] = payload;
            return true;
        };
        return io;
    }
};

TraversalCondition Range(const std::string& name, const double min, const double max) {
    TraversalCondition condition;
    condition.name = name;
    condition.hasMin = condition.hasMax = true;
    condition.min = min;
    condition.max = max;
    return condition;
}

struct Rig final {
    MemoryFiles files;
    TakedownDocument document{files.Io()};
    Rig() {
        EXPECT_TRUE(CreateStarterTakedownSet(files.Io(), "silent.aetakedown"));
        EXPECT_TRUE(document.Open("silent.aetakedown").IsOk());
    }
};

const TraversalNumberFn kNoNumbers = [](const std::string&, double&) { return false; };

TEST(TakedownDocumentTest, TheStarterIsValidAndOpens) {
    Rig rig;
    EXPECT_TRUE(rig.document.IsOpen());
    EXPECT_FALSE(rig.document.IsDirty());
    EXPECT_EQ(rig.document.Set().id, "silent");
    ASSERT_EQ(rig.document.Set().rows.size(), 1U);
    EXPECT_EQ(rig.document.Set().rows[0].id, "front");
    EXPECT_TRUE(ValidateTakedownSet(rig.document.Set()).empty());
}

TEST(TakedownDocumentTest, OpeningRefusesWhatIsNotATakedownSet) {
    MemoryFiles files;
    TakedownDocument document(files.Io());
    EXPECT_FALSE(document.Open("missing.aetakedown").IsOk());
    files.files["bad.aetakedown"] = R"({"schemaVersion":1,"id":"x","rows":[]})";
    const DocumentResult result = document.Open("bad.aetakedown");
    EXPECT_FALSE(result.IsOk());
    EXPECT_FALSE(document.IsOpen());
    EXPECT_NE(document.SetId("y"), "") << "nothing is open";
}

TEST(TakedownDocumentTest, TheLibraryIsOneUndoStepAndIsSaved) {
    Rig rig;
    EXPECT_EQ(rig.document.SetLibrary("Animations/moves.aeanimlib"), "");
    EXPECT_EQ(rig.document.Set().library, "Animations/moves.aeanimlib");
    EXPECT_NE(rig.document.SetLibrary("/abs.aeanimlib"), "");
    EXPECT_EQ(rig.document.Set().library, "Animations/moves.aeanimlib") << "a refused one changes nothing";
    EXPECT_TRUE(rig.document.Save().IsOk());
    EXPECT_NE(rig.files.files["silent.aetakedown"].find("Animations/moves.aeanimlib"), std::string::npos);
    EXPECT_TRUE(rig.document.Undo());
    EXPECT_EQ(rig.document.Set().library, "");
}

TEST(TakedownDocumentTest, EveryEditIsOneUndoStepAndSaveWritesWhatIsEdited) {
    Rig rig;
    EXPECT_EQ(rig.document.SetAnchorSide(0U, AnchorSide::Victim), "");
    EXPECT_EQ(rig.document.SetTolerance(0U, 0.5F, 0.9F), "");
    EXPECT_EQ(rig.document.SetClip(0U, TakedownWho::Attacker, "strike"), "");
    EXPECT_EQ(rig.document.SetClip(0U, TakedownWho::Victim, "fall"), "");
    PlanarPose anchor;
    anchor.position = Math::Vector3{0.0F, 0.0F, 0.4F};
    anchor.yaw = 0.5F;
    EXPECT_EQ(rig.document.SetRoleAnchor(0U, TakedownWho::Victim, anchor), "");
    Handoff ragdoll;
    ragdoll.kind = HandoffKind::Ragdoll;
    ragdoll.impulse = Math::Vector3{0.0F, 0.5F, 2.0F};
    ragdoll.blend = 0.1F;
    EXPECT_EQ(rig.document.SetHandoff(0U, HandoffSlot::Exit, TakedownWho::Victim, ragdoll), "");
    EXPECT_TRUE(rig.document.IsDirty());

    const TakedownRow& row = rig.document.Set().rows[0];
    EXPECT_EQ(row.anchor, AnchorSide::Victim);
    EXPECT_FLOAT_EQ(row.toleranceGround, 0.5F);
    EXPECT_EQ(row.pair.roles[0].clip, "strike");
    EXPECT_EQ(row.pair.roles[1].clip, "fall");
    EXPECT_FLOAT_EQ(row.pair.roles[1].anchor.yaw, 0.5F);
    EXPECT_EQ(row.exit.victim.kind, HandoffKind::Ragdoll);

    ASSERT_TRUE(rig.document.Save().IsOk());
    EXPECT_FALSE(rig.document.IsDirty());
    TakedownDocument again(rig.files.Io());
    ASSERT_TRUE(again.Open("silent.aetakedown").IsOk());
    EXPECT_EQ(again.Set(), rig.document.Set());

    // Six edits, six steps back, and forward again.
    int steps = 0;
    while (rig.document.Undo()) {
        ++steps;
    }
    EXPECT_EQ(steps, 6);
    EXPECT_EQ(rig.document.Set().rows[0].anchor, AnchorSide::Between);
    EXPECT_TRUE(rig.document.IsDirty());
    while (rig.document.Redo()) {
    }
    EXPECT_EQ(rig.document.Set(), again.Set());
    EXPECT_EQ(rig.document.SetAnchorSide(0U, AnchorSide::Attacker), "");
    EXPECT_FALSE(rig.document.CanRedo()) << "a new edit drops the redo history";
}

TEST(TakedownDocumentTest, AnEditThatWouldMakeTheSetInvalidIsRefusedAndChangesNothing) {
    Rig rig;
    const TakedownSet before = rig.document.Set();
    EXPECT_NE(rig.document.SetTolerance(0U, 0.0F, 0.5F), "");
    EXPECT_NE(rig.document.SetClip(0U, TakedownWho::Attacker, ""), "");
    Handoff clip;
    clip.kind = HandoffKind::Clip;   // a clip handoff needs its clip
    EXPECT_NE(rig.document.SetHandoff(0U, HandoffSlot::Exit, TakedownWho::Attacker, clip), "");
    Handoff push;
    push.kind = HandoffKind::Ragdoll;
    push.impulse = Math::Vector3{0.0F, 0.0F, 500.0F};   // above 100 m/s
    EXPECT_NE(rig.document.SetHandoff(0U, HandoffSlot::Interrupted, TakedownWho::Victim, push), "");
    EXPECT_NE(rig.document.SetStartCondition(0U, 0U, Range("partner.nothing", 0.0, 1.0)), "");
    EXPECT_NE(rig.document.SetClip(7U, TakedownWho::Attacker, "x"), "");
    EXPECT_NE(rig.document.RemoveRow(0U), "") << "the last row stays";
    EXPECT_EQ(rig.document.Set(), before);
    EXPECT_FALSE(rig.document.CanUndo());
    EXPECT_FALSE(rig.document.IsDirty());
}

TEST(TakedownDocumentTest, RowsAreAddedDuplicatedMovedRenamedAndRemoved) {
    Rig rig;
    EXPECT_EQ(rig.document.AddRow(0, "rear"), "");
    EXPECT_NE(rig.document.AddRow(0, "rear"), "") << "the id is taken";
    EXPECT_EQ(rig.document.AddRow(-1, "side"), "");
    ASSERT_EQ(rig.document.Set().rows.size(), 3U);
    EXPECT_EQ(rig.document.Set().rows[0].id, "side");
    EXPECT_EQ(rig.document.Set().rows[2].id, "rear");
    EXPECT_EQ(rig.document.DuplicateRow(1U), "");
    EXPECT_EQ(rig.document.Set().rows[2].id, "front_2");
    EXPECT_EQ(rig.document.Set().rows[2].pair.id, "front_2") << "the pair follows the row";
    EXPECT_EQ(rig.document.MoveRow(2U, 0U), "");
    EXPECT_EQ(rig.document.Set().rows[0].id, "front_2");
    EXPECT_EQ(rig.document.RenameRow(0U, "front_alt"), "");
    EXPECT_NE(rig.document.RenameRow(0U, "rear"), "");
    EXPECT_EQ(rig.document.Set().rows[0].pair.id, "front_alt");
    EXPECT_EQ(rig.document.RemoveRow(0U), "");
    EXPECT_EQ(rig.document.Set().rows.size(), 3U);
    EXPECT_NE(rig.document.MoveRow(0U, 9U), "");
    EXPECT_NE(rig.document.AddRow(5, "x"), "");
}

TEST(TakedownDocumentTest, StartConditionsAreAddedChangedAndRemovedAndNoneMeansAnywhere) {
    Rig rig;
    EXPECT_EQ(rig.document.AddStartCondition(0U, Range("partner.turn", 0.0, 0.8)), "");
    EXPECT_EQ(rig.document.Set().rows[0].pair.start.size(), 2U);
    EXPECT_EQ(rig.document.SetStartCondition(0U, 1U, Range("partner.turn", 0.0, 0.5)), "");
    EXPECT_EQ(rig.document.Set().rows[0].pair.start[1].max, 0.5);
    EXPECT_EQ(rig.document.RemoveStartCondition(0U, 0U), "");
    EXPECT_EQ(rig.document.RemoveStartCondition(0U, 0U), "") << "a row with no condition fits anywhere";
    EXPECT_TRUE(rig.document.Set().rows[0].pair.start.empty());
    EXPECT_NE(rig.document.RemoveStartCondition(0U, 0U), "");
    EXPECT_NE(rig.document.AddStartCondition(0U, Range("partner.turn", 2.0, 1.0)), "") << "an upside-down range";
}

TEST(TakedownDocumentTest, TheTestSaysWhichRowsFitAndWhyTheOthersDoNot) {
    Rig rig;
    // Rear: the victim ahead and facing away; front: the victim ahead and facing back.
    ASSERT_EQ(rig.document.RenameRow(0U, "rear"), "");
    ASSERT_EQ(rig.document.AddStartCondition(0U, Range("partner.turn", 0.0, 0.8)), "");
    ASSERT_EQ(rig.document.AddRow(0, "front"), "");
    ASSERT_EQ(rig.document.SetStartCondition(1U, 0U, Range("partner.distance", 0.0, 2.5)), "");
    ASSERT_EQ(rig.document.AddStartCondition(1U, Range("partner.turn", 2.0, 3.2)), "");

    PlanarPose attacker;
    PlanarPose facingAway;
    facingAway.position = Math::Vector3{0.0F, 0.0F, 1.5F};
    facingAway.yaw = 0.0F;
    TakedownTestResult result = rig.document.Test(attacker, facingAway, kNoNumbers);
    ASSERT_EQ(result.rows.size(), 2U);
    EXPECT_TRUE(result.rows[0].fits) << "rear: victim faces the way the attacker faces";
    EXPECT_FALSE(result.rows[1].fits);
    EXPECT_NE(result.rows[1].reason.find("partner.turn is"), std::string::npos) << result.rows[1].reason;
    EXPECT_EQ(result.ranked, std::vector<std::size_t>{0U});
    EXPECT_FALSE(result.rows[0].ready) << "1.5 m away: the clips want them closer";
    EXPECT_GT(result.rows[0].attackerGround + result.rows[0].victimGround, 0.0F);

    PlanarPose facingBack = facingAway;
    facingBack.yaw = 3.14159F;
    result = rig.document.Test(attacker, facingBack, kNoNumbers);
    EXPECT_TRUE(result.rows[1].fits);
    EXPECT_FALSE(result.rows[0].fits);

    PlanarPose far;
    far.position = Math::Vector3{0.0F, 0.0F, 9.0F};
    result = rig.document.Test(attacker, far, kNoNumbers);
    EXPECT_TRUE(result.ranked.empty());
    EXPECT_NE(result.rows[0].reason.find("partner.distance is 9"), std::string::npos) << result.rows[0].reason;

    PlanarPose broken;
    broken.position = Math::Vector3{std::numeric_limits<float>::quiet_NaN(), 0.0F, 0.0F};
    result = rig.document.Test(attacker, broken, kNoNumbers);
    EXPECT_FALSE(result.problem.empty());
    EXPECT_TRUE(result.ranked.empty());
}

TEST(TakedownDocumentTest, ANumberOfTheGraphCanBeAConditionAndIsReportedMissingWhenNotGiven) {
    Rig rig;
    ASSERT_EQ(rig.document.AddStartCondition(0U, Range("env.wallDistance", 0.0, 0.3)), "");
    PlanarPose attacker;
    PlanarPose victim;
    victim.position = Math::Vector3{0.0F, 0.0F, 1.0F};
    TakedownTestResult result = rig.document.Test(attacker, victim, kNoNumbers);
    EXPECT_FALSE(result.rows[0].fits);
    EXPECT_EQ(result.rows[0].reason, "no value for env.wallDistance");
    result = rig.document.Test(attacker, victim, [](const std::string& name, double& out) {
        out = 0.1;
        return name == "env.wallDistance";
    });
    EXPECT_TRUE(result.rows[0].fits);
}

TEST(TakedownDocumentTest, ProblemsNameRepeatedRowsAndClipsTheLibraryLacks) {
    Rig rig;
    EXPECT_TRUE(rig.document.Problems().empty());
    ASSERT_EQ(rig.document.DuplicateRow(0U), "");
    std::vector<TakedownProblem> problems = rig.document.Problems();
    ASSERT_EQ(problems.size(), 1U);
    EXPECT_EQ(problems[0].kind, TakedownProblem::Kind::Repeated);
    EXPECT_EQ(problems[0].row, 1);

    ASSERT_EQ(rig.document.SetClip(0U, TakedownWho::Attacker, "strike"), "");
    Handoff play;
    play.kind = HandoffKind::Clip;
    play.clip = "get_up";
    ASSERT_EQ(rig.document.SetHandoff(0U, HandoffSlot::Exit, TakedownWho::Victim, play), "");
    problems = rig.document.Problems([](const std::string& clip) { return clip == "strike"; });
    const auto missing = std::ranges::count_if(problems, [](const TakedownProblem& p) { return p.kind == TakedownProblem::Kind::ClipMissing; });
    // "get_up" on row 0, and the starter clips of row 0's victim and of the copy's two roles.
    EXPECT_EQ(missing, 4);
    const auto named = std::ranges::any_of(problems, [](const TakedownProblem& p) { return p.text.find("\"get_up\"") != std::string::npos; });
    EXPECT_TRUE(named);
    EXPECT_TRUE(rig.document.Problems([](const std::string&) { return true; }).size() == 1U) << "only the repeated row remains";
}

} // namespace
} // namespace AE::PoseDrive
