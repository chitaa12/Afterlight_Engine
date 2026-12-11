// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "posedrive_interaction_document.h"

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
            if (found == files.end() || kind != kPoseInteractionKind) {
                return std::nullopt;
            }
            return found->second;
        };
        io.write = [this](const std::string& path, std::uint32_t kind, const std::string& payload) {
            if (kind != kPoseInteractionKind) {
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
    InteractionDocument document{files.Io()};
    Rig() {
        EXPECT_TRUE(CreateStarterInteractionSet(files.Io(), "handshake.aeinteraction"));
        EXPECT_TRUE(document.Open("handshake.aeinteraction").IsOk());
    }
};

const TraversalNumberFn kNoNumbers = [](const std::string&, double&) { return false; };

TEST(InteractionDocumentTest, TheStarterIsValidAndOpens) {
    Rig rig;
    EXPECT_TRUE(rig.document.IsOpen());
    EXPECT_FALSE(rig.document.IsDirty());
    EXPECT_EQ(rig.document.Set().id, "handshake");
    ASSERT_EQ(rig.document.Set().roles.size(), 2U);
    EXPECT_TRUE(ValidateInteractionSet(rig.document.Set()).empty());
}

TEST(InteractionDocumentTest, EditingOneVariantRetainsOtherPairsAndDirectedSettings) {
    Rig fixture;
    InteractionSet first = fixture.document.Set();
    first.id = "first";
    InteractionSet second = fixture.document.Set();
    second.id = "second";
    DirectedInteractionProfile profile;
    profile.initiator = "leader";
    profile.recipient = "partner";
    profile.completed.recipient.kind = InteractionExitKind::Clip;
    profile.completed.recipient.clip = "follow-up";
    const InteractionVariants original{"group", "Animations/moves.acast", {{first, profile}, {second, std::nullopt}}};
    const std::string filename = "variants.asset";
    fixture.files.files[filename] = WriteInteractionVariantsJson(original);
    ASSERT_FALSE(fixture.files.files[filename].empty());
    ASSERT_TRUE(fixture.document.Open(filename).IsOk());
    EXPECT_FALSE(fixture.document.SelectVariant(10));
    ASSERT_TRUE(fixture.document.SelectVariant(1));
    EXPECT_FALSE(fixture.document.IsDirty());
    EXPECT_EQ(fixture.document.Set().library, original.library);
    EXPECT_EQ(fixture.document.SetRoleClip(0, "new-clip"), "");
    ASSERT_TRUE(fixture.document.Undo());
    EXPECT_EQ(fixture.document.Set(), (InteractionSet{second.id, original.library, second.leader,
                                                      second.roles, second.links, second.start, second.correction}));
    ASSERT_TRUE(fixture.document.Redo());
    ASSERT_TRUE(fixture.document.Save().IsOk());
    InteractionVariants saved;
    ASSERT_TRUE(ParseInteractionVariants(fixture.files.files[filename], saved).IsValid());
    EXPECT_EQ(saved.id, original.id);
    EXPECT_EQ(saved.library, original.library);
    ASSERT_EQ(saved.variants.size(), 2U);
    EXPECT_EQ(saved.variants[0], original.variants[0]);
    EXPECT_EQ(saved.variants[1].pair.roles[0].clip, "new-clip");
}

TEST(InteractionDocumentTest, AddingDirectedVariantExplicitlyUpgradesAndPreservesTheOriginal) {
    Rig rig;
    const std::string path = "handshake.aeinteraction";
    const auto originalFile = rig.files.files[path];
    const auto original = rig.document.Variants();
    InteractionSet v1;
    ASSERT_TRUE(ParseInteractionSet(originalFile, v1).IsValid());
    EXPECT_NE(rig.document.AddDirectedVariant(v1.id), "");
    EXPECT_FALSE(rig.document.IsDirty());
    ASSERT_EQ(rig.document.AddDirectedVariant("paired"), "");
    ASSERT_EQ(rig.document.Variants().variants.size(), 2U);
    EXPECT_EQ(rig.document.SelectedVariant(), 1U);
    EXPECT_EQ(rig.document.Variants().variants[0], original.variants.front());
    EXPECT_EQ(rig.document.Set().id, "paired");
    const auto& added = rig.document.Variants().variants[1];
    ASSERT_TRUE(added.directed.has_value());
    EXPECT_EQ(added.directed->initiator, "leader");
    EXPECT_EQ(added.directed->recipient, "partner");
    EXPECT_EQ(added.pair.roles, v1.roles);
    EXPECT_EQ(rig.files.files[path], originalFile);

    ASSERT_TRUE(rig.document.Undo());
    EXPECT_EQ(rig.document.SelectedVariant(), 0U);
    EXPECT_EQ(rig.document.Variants(), original);
    EXPECT_FALSE(rig.document.IsDirty());
    ASSERT_TRUE(rig.document.Save().IsOk());
    EXPECT_TRUE(ParseInteractionSet(rig.files.files[path], v1).IsValid());
    ASSERT_TRUE(rig.document.Redo());
    EXPECT_EQ(rig.document.SelectedVariant(), 1U);
    ASSERT_TRUE(rig.document.Save().IsOk());
    EXPECT_FALSE(ParseInteractionSet(rig.files.files[path], v1).IsValid());
    ASSERT_TRUE(rig.document.Open(path).IsOk());
    EXPECT_EQ(rig.document.Variants().variants[0], original.variants.front());
    EXPECT_EQ(rig.document.Variants().variants.size(), 2U);

    EXPECT_EQ(rig.document.AddRole("third"), "");
    EXPECT_NE(rig.document.AddDirectedVariant("too-many"), "");
    ASSERT_TRUE(rig.document.SelectVariant(1U));
    ASSERT_EQ(rig.document.AddDirectedVariant("paired-copy"), "");
    EXPECT_EQ(rig.document.Variants().variants[2].directed, rig.document.Variants().variants[1].directed);
}

TEST(InteractionDocumentTest, DirectedSetupEditsOneVariantAndRenamesRoleReferences) {
    Rig rig;
    InteractionSet pair = rig.document.Set();
    pair.id = "directed";
    InteractionSet other = pair;
    other.id = "ordinary";
    DirectedInteractionProfile profile;
    profile.initiator = "leader";
    profile.recipient = "partner";
    profile.completed.recipient.kind = InteractionExitKind::Clip;
    profile.completed.recipient.clip = "exit-clip";
    const InteractionVariants initial{"group", {}, {{pair, profile}, {other, std::nullopt}}};
    const std::string path = "directed.asset";
    rig.files.files[path] = WriteInteractionVariantsJson(initial);
    ASSERT_TRUE(rig.document.Open(path).IsOk());

    EXPECT_NE(rig.document.SetDirectedApproach("leader", "leader", InteractionAnchor::Between, 0.5F, 0.6F), "");
    EXPECT_NE(rig.document.SetDirectedApproach("partner", "leader", InteractionAnchor::Recipient, -1.0F, 0.6F), "");
    EXPECT_NE(rig.document.SetLeader("partner"), "");
    EXPECT_FALSE(rig.document.IsDirty());
    EXPECT_FALSE(rig.document.CanUndo());

    ASSERT_EQ(rig.document.SetDirectedApproach("partner", "leader", InteractionAnchor::Recipient, 0.42F, 0.8F), "");
    EXPECT_EQ(rig.document.Set().leader, "partner");
    EXPECT_EQ(rig.document.Variants().variants[0].directed->completed, profile.completed);
    ASSERT_EQ(rig.document.RenameRole(1, "initiating-role"), "");
    EXPECT_EQ(rig.document.Variants().variants[0].directed->initiator, "initiating-role");
    EXPECT_EQ(rig.document.Set().leader, "initiating-role");
    EXPECT_EQ(rig.document.Variants().variants[1], initial.variants[1]);
    ASSERT_TRUE(rig.document.Undo());
    EXPECT_EQ(rig.document.Set().leader, "partner");
    ASSERT_TRUE(rig.document.Undo());
    EXPECT_EQ(rig.document.Variants(), initial);
    ASSERT_TRUE(rig.document.Redo());
    ASSERT_TRUE(rig.document.Redo());
    ASSERT_TRUE(rig.document.Save().IsOk());
    ASSERT_TRUE(rig.document.Open(path).IsOk());
    const auto& saved = *rig.document.Variants().variants[0].directed;
    EXPECT_EQ(saved.initiator, "initiating-role");
    EXPECT_EQ(saved.recipient, "leader");
    EXPECT_EQ(saved.anchor, InteractionAnchor::Recipient);
    EXPECT_FLOAT_EQ(saved.approachDistanceTolerance, 0.42F);
    EXPECT_FLOAT_EQ(saved.approachAngleTolerance, 0.8F);
    EXPECT_EQ(saved.completed, profile.completed);
    ASSERT_TRUE(rig.document.SelectVariant(1));
    EXPECT_NE(rig.document.SetDirectedApproach("leader", "partner", InteractionAnchor::Between, 0.42F, 0.8F), "");
    EXPECT_FALSE(rig.document.IsDirty());
}

TEST(InteractionDocumentTest, DirectedExitEditsArePerRoleAndPhaseAndPersist) {
    Rig rig;
    InteractionSet pair = rig.document.Set();
    pair.id = "directed";
    InteractionSet regular = pair;
    regular.id = "regular";
    DirectedInteractionProfile profile;
    profile.initiator = "leader";
    profile.recipient = "partner";
    const InteractionVariants initial{"test-exits", {}, {{pair, profile}, {regular, std::nullopt}}};
    const std::string path = "exits.asset";
    rig.files.files[path] = WriteInteractionVariantsJson(initial);
    ASSERT_TRUE(rig.document.Open(path).IsOk());
    using Phase = DirectedExitPhase;
    using Role = DirectedParticipant;

    const InteractionExit followUp{InteractionExitKind::Clip, "finish", 0.45F, {}};
    const InteractionExit ragdoll{InteractionExitKind::Ragdoll, {}, 0.1F, {0.0F, 0.2F, -0.2F}};
    const InteractionExit release{InteractionExitKind::Release, {}, 0.85F, {}};
    const InteractionExit otherClip{InteractionExitKind::Clip, "recover", 0.0F, {}};
    EXPECT_NE(rig.document.SetDirectedExit(Phase::Completed, Role::Initiator,
                                          {InteractionExitKind::Clip, {}, 0.5F, {}}), "");
    EXPECT_NE(rig.document.SetDirectedExit(Phase::Interrupted, Role::Recipient,
                                          {InteractionExitKind::Release, {}, -1.0F, {}}), "");
    EXPECT_NE(rig.document.SetDirectedExit(static_cast<Phase>(14), Role::Initiator, followUp), "");
    EXPECT_FALSE(rig.document.CanUndo());

    ASSERT_EQ(rig.document.SetDirectedExit(Phase::Completed, Role::Initiator, followUp), "");
    ASSERT_EQ(rig.document.SetDirectedExit(Phase::Completed, Role::Recipient, ragdoll), "");
    ASSERT_EQ(rig.document.SetDirectedExit(Phase::Interrupted, Role::Initiator, release), "");
    ASSERT_EQ(rig.document.SetDirectedExit(Phase::Interrupted, Role::Recipient, otherClip), "");
    EXPECT_EQ(rig.document.Variants().variants[1], initial.variants[1]);
    EXPECT_EQ(rig.document.Set(), pair);
    ASSERT_TRUE(rig.document.SelectVariant(1));
    EXPECT_NE(rig.document.SetDirectedExit(Phase::Completed, Role::Initiator, release), "");
    ASSERT_TRUE(rig.document.Undo());
    EXPECT_EQ(rig.document.SelectedVariant(), 0U);
    EXPECT_EQ(rig.document.Variants().variants[0].directed->interrupted.recipient, profile.interrupted.recipient);
    ASSERT_TRUE(rig.document.Redo());
    ASSERT_TRUE(rig.document.Save().IsOk());
    ASSERT_TRUE(rig.document.Open(path).IsOk());
    const auto& saved = *rig.document.Variants().variants[0].directed;
    EXPECT_EQ(saved.completed, (InteractionExits{followUp, ragdoll}));
    EXPECT_EQ(saved.interrupted, (InteractionExits{release, otherClip}));
    EXPECT_EQ(saved.approachDistanceTolerance, profile.approachDistanceTolerance);
    EXPECT_EQ(rig.document.Variants().variants[1], initial.variants[1]);
}

TEST(InteractionDocumentTest, OpeningRefusesWhatIsNotAnInteractionSet) {
    MemoryFiles files;
    InteractionDocument document(files.Io());
    EXPECT_FALSE(document.Open("missing.aeinteraction").IsOk());
    files.files["bad.aeinteraction"] = R"({"schemaVersion":1,"id":"x","roles":[]})";
    EXPECT_FALSE(document.Open("bad.aeinteraction").IsOk());
    EXPECT_FALSE(document.IsOpen());
    EXPECT_NE(document.SetId("y"), "");
}

TEST(InteractionDocumentTest, TheLibraryIsOneUndoStepAndIsSaved) {
    Rig rig;
    EXPECT_EQ(rig.document.SetLibrary("Animations/moves.acast"), "");
    EXPECT_NE(rig.document.SetLibrary("/abs.acast"), "");
    EXPECT_EQ(rig.document.Set().library, "Animations/moves.acast") << "a refused one changes nothing";
    EXPECT_TRUE(rig.document.Save().IsOk());
    EXPECT_NE(rig.files.files["handshake.aeinteraction"].find("Animations/moves.acast"), std::string::npos);
    EXPECT_TRUE(rig.document.Undo());
    EXPECT_EQ(rig.document.Set().library, "");
}

TEST(InteractionDocumentTest, EveryEditIsOneUndoStepAndSaveWritesWhatIsEdited) {
    Rig rig;
    EXPECT_EQ(rig.document.SetRoleClip(0U, "greet_a"), "");
    EXPECT_EQ(rig.document.SetRoleClip(1U, "greet_b"), "");
    PlanarPose anchor;
    anchor.position = Math::Vector3{0.0F, 0.0F, 0.4F};
    anchor.yaw = 0.5F;
    EXPECT_EQ(rig.document.SetRoleAnchor(1U, anchor), "");
    EXPECT_EQ(rig.document.AddContact(0U, InteractionContact{"hand", Math::Vector3{0.3F, 1.0F, 0.4F}}), "");
    EXPECT_EQ(rig.document.AddContact(1U, InteractionContact{"hand", Math::Vector3{-0.3F, 1.0F, 0.4F}}), "");
    EXPECT_EQ(rig.document.AddLink(ContactLink{"leader", "hand", "partner", "hand", 1.0F}), "");
    EXPECT_EQ(rig.document.SetCorrection(0.2F, 0.6F), "");
    EXPECT_TRUE(rig.document.IsDirty());

    ASSERT_TRUE(rig.document.Save().IsOk());
    EXPECT_FALSE(rig.document.IsDirty());
    InteractionDocument again(rig.files.Io());
    ASSERT_TRUE(again.Open("handshake.aeinteraction").IsOk());
    EXPECT_EQ(again.Set(), rig.document.Set());

    int steps = 0;
    while (rig.document.Undo()) {
        ++steps;
    }
    EXPECT_EQ(steps, 7);
    EXPECT_TRUE(rig.document.Set().links.empty());
    while (rig.document.Redo()) {
    }
    EXPECT_EQ(rig.document.Set(), again.Set());
    EXPECT_EQ(rig.document.SetCorrection(0.0F, 1.0F), "");
    EXPECT_FALSE(rig.document.CanRedo());
}

TEST(InteractionDocumentTest, AnEditThatWouldMakeTheSetInvalidIsRefusedAndChangesNothing) {
    Rig rig;
    const InteractionSet before = rig.document.Set();
    EXPECT_NE(rig.document.SetRoleClip(0U, ""), "");
    EXPECT_NE(rig.document.SetCorrection(0.8F, 0.2F), "");
    EXPECT_NE(rig.document.SetLeader("nobody"), "");
    EXPECT_NE(rig.document.AddLink(ContactLink{"leader", "hand", "partner", "hand", 1.0F}), "") << "no such contacts";
    EXPECT_NE(rig.document.AddLink(ContactLink{"leader", "x", "leader", "y", 1.0F}), "");
    EXPECT_NE(rig.document.AddStartCondition(Range("partner.nothing", 0.0, 1.0)), "");
    EXPECT_NE(rig.document.AddRole("leader"), "");
    EXPECT_NE(rig.document.RemoveRole(0U), "") << "two roles are the least";
    EXPECT_NE(rig.document.SetRoleClip(9U, "x"), "");
    EXPECT_EQ(rig.document.Set(), before);
    EXPECT_FALSE(rig.document.CanUndo());
    EXPECT_FALSE(rig.document.IsDirty());
}

TEST(InteractionDocumentTest, RolesAndContactsCarryTheirLinksWhenRenamedAndLoseThemWhenRemoved) {
    Rig rig;
    ASSERT_EQ(rig.document.AddContact(0U, InteractionContact{"hand", Math::Vector3{0.3F, 1.0F, 0.4F}}), "");
    ASSERT_EQ(rig.document.AddContact(1U, InteractionContact{"hand", Math::Vector3{-0.3F, 1.0F, 0.4F}}), "");
    ASSERT_EQ(rig.document.AddLink(ContactLink{"leader", "hand", "partner", "hand", 1.0F}), "");

    ASSERT_EQ(rig.document.RenameRole(0U, "host"), "");
    EXPECT_EQ(rig.document.Set().leader, "host");
    EXPECT_EQ(rig.document.Set().links[0].fromRole, "host");
    EXPECT_NE(rig.document.RenameRole(1U, "host"), "") << "the id is taken";

    ASSERT_EQ(rig.document.SetContact(1U, 0U, InteractionContact{"palm", Math::Vector3{-0.3F, 1.0F, 0.4F}}), "");
    EXPECT_EQ(rig.document.Set().links[0].toContact, "palm");

    ASSERT_EQ(rig.document.AddRole("guest"), "");
    EXPECT_EQ(rig.document.Set().roles.size(), 3U);
    EXPECT_EQ(rig.document.Set().roles[2].clip, "interaction_guest");

    ASSERT_EQ(rig.document.RemoveContact(1U, 0U), "");
    EXPECT_TRUE(rig.document.Set().links.empty()) << "a link to a contact that is gone goes too";

    EXPECT_NE(rig.document.AddLink(ContactLink{"host", "hand", "partner", "palm", 1.0F}), "") << "the contact is gone";
}

TEST(InteractionDocumentTest, RemovingTheLeaderFallsBackToTheFirstRole) {
    Rig rig;
    ASSERT_EQ(rig.document.AddRole("guest"), "");
    ASSERT_EQ(rig.document.RemoveRole(0U), "");
    EXPECT_TRUE(rig.document.Set().leader.empty());
    EXPECT_EQ(LeaderOf(rig.document.Set()).id, "partner");
}

TEST(InteractionDocumentTest, StartConditionsAreAddedChangedAndRemovedAndNoneMeansAnywhere) {
    Rig rig;
    EXPECT_EQ(rig.document.AddStartCondition(Range("partner.turn", 2.0, 3.2)), "");
    EXPECT_EQ(rig.document.Set().start.size(), 2U);
    EXPECT_EQ(rig.document.SetStartCondition(1U, Range("partner.turn", 2.5, 3.2)), "");
    EXPECT_EQ(rig.document.Set().start[1].min, 2.5);
    EXPECT_EQ(rig.document.RemoveStartCondition(0U), "");
    EXPECT_EQ(rig.document.RemoveStartCondition(0U), "");
    EXPECT_TRUE(rig.document.Set().start.empty());
    EXPECT_NE(rig.document.RemoveStartCondition(0U), "");
    EXPECT_NE(rig.document.AddStartCondition(Range("partner.turn", 2.0, 1.0)), "") << "an upside-down range";
}

TEST(InteractionDocumentTest, TheTestSaysWhetherTheSetFitsWhyNotAndWhereTheClipsWouldBePut) {
    Rig rig;
    ASSERT_EQ(rig.document.AddContact(0U, InteractionContact{"hand", Math::Vector3{0.3F, 1.0F, 0.4F}}), "");
    ASSERT_EQ(rig.document.AddContact(1U, InteractionContact{"hand", Math::Vector3{-0.3F, 1.0F, 0.4F}}), "");
    ASSERT_EQ(rig.document.AddLink(ContactLink{"leader", "hand", "partner", "hand", 1.0F}), "");

    PlanarPose leader;
    PlanarPose partner;
    partner.position = Math::Vector3{0.0F, 0.0F, 1.5F};
    partner.yaw = 3.14159F;
    InteractionTestResult result = rig.document.Test(leader, partner, kNoNumbers);
    EXPECT_TRUE(result.fits) << result.reason;
    EXPECT_TRUE(result.placed);
    ASSERT_EQ(result.places.size(), 2U);
    ASSERT_EQ(result.residuals.size(), 2U);
    EXPECT_NEAR(result.anchor.position.z, 0.75F, 1e-4F) << "the middle of the two";
    EXPECT_EQ(result.residuals[0], 0.0F) << "the leader keeps its place";

    partner.position = Math::Vector3{0.0F, 0.0F, 9.0F};
    result = rig.document.Test(leader, partner, kNoNumbers);
    EXPECT_FALSE(result.fits);
    EXPECT_FALSE(result.placed);
    EXPECT_NE(result.reason.find("partner.distance is 9"), std::string::npos) << result.reason;

    PlanarPose broken;
    broken.position = Math::Vector3{std::numeric_limits<float>::quiet_NaN(), 0.0F, 0.0F};
    result = rig.document.Test(leader, broken, kNoNumbers);
    EXPECT_FALSE(result.problem.empty());
    EXPECT_FALSE(result.fits);
}

TEST(InteractionDocumentTest, MovingThePreviewPartnerKeepsTheLeaderAtTheSameTestPose) {
    Rig rig;
    ASSERT_EQ(rig.document.SetLeader("partner"), ""); // The leader need not be first in the role list.
    PlanarPose leader{Math::Vector3{2.0F, 0.0F, -1.0F}, 0.8F};
    const PlanarPose near{Math::Vector3{2.0F, 0.0F, 0.0F}, 1.0F};
    const PlanarPose far{Math::Vector3{4.0F, 0.0F, 4.0F}, -0.8F};
    const InteractionSet& set = rig.document.Set();
    EXPECT_EQ(InteractionTestPreviewPose(set, "partner", leader, near), leader);
    EXPECT_EQ(InteractionTestPreviewPose(set, "partner", leader, far), leader);
    EXPECT_EQ(InteractionTestPreviewPose(set, "leader", leader, near), near);
    EXPECT_EQ(InteractionTestPreviewPose(set, "leader", leader, far), far);
    EXPECT_FALSE(InteractionTestPreviewPose(set, "missing", leader, far).has_value());
    EXPECT_FALSE(rig.document.Test(leader, far, kNoNumbers).fits) << "Preview remains placeable outside the match range";
}

TEST(InteractionDocumentTest, ANumberOfTheGraphCanBeAConditionAndIsReportedMissingWhenNotGiven) {
    Rig rig;
    ASSERT_EQ(rig.document.AddStartCondition(Range("env.wallDistance", 0.0, 0.3)), "");
    PlanarPose leader;
    PlanarPose partner;
    partner.position = Math::Vector3{0.0F, 0.0F, 1.0F};
    InteractionTestResult result = rig.document.Test(leader, partner, kNoNumbers);
    EXPECT_FALSE(result.fits);
    EXPECT_EQ(result.reason, "no value for env.wallDistance");
    result = rig.document.Test(leader, partner, [](const std::string& name, double& out) {
        out = 0.1;
        return name == "env.wallDistance";
    });
    EXPECT_TRUE(result.fits);
}

TEST(InteractionDocumentTest, AGroupOfMoreThanTwoIsNotTestedBecauseTheSearchPlaysPairs) {
    Rig rig;
    ASSERT_EQ(rig.document.AddRole("guest"), "");
    const InteractionTestResult result = rig.document.Test(PlanarPose{}, PlanarPose{}, kNoNumbers);
    EXPECT_FALSE(result.fits);
    EXPECT_NE(result.problem.find("3 roles"), std::string::npos);
}

TEST(InteractionDocumentTest, ProblemsNameClipsTheLibraryLacksAndFollowersWithNoLinkToTheLeader) {
    Rig rig;
    std::vector<InteractionProblem> problems = rig.document.Problems();
    ASSERT_EQ(problems.size(), 1U);
    EXPECT_EQ(problems[0].kind, InteractionProblem::Kind::Unlinked);
    EXPECT_EQ(problems[0].role, 1);

    problems = rig.document.Problems([](const std::string& clip) { return clip == "interaction_leader"; });
    const auto missing = std::ranges::count_if(problems, [](const InteractionProblem& p) { return p.kind == InteractionProblem::Kind::ClipMissing; });
    EXPECT_EQ(missing, 1);

    ASSERT_EQ(rig.document.AddContact(0U, InteractionContact{"hand", Math::Vector3{0.3F, 1.0F, 0.4F}}), "");
    ASSERT_EQ(rig.document.AddContact(1U, InteractionContact{"hand", Math::Vector3{-0.3F, 1.0F, 0.4F}}), "");
    ASSERT_EQ(rig.document.AddLink(ContactLink{"leader", "hand", "partner", "hand", 1.0F}), "");
    EXPECT_TRUE(rig.document.Problems([](const std::string&) { return true; }).empty());
}

} // namespace
} // namespace AE::PoseDrive
