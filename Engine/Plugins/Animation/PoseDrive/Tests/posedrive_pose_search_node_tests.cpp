// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "posedrive_pose_search_node.h"

#include "posedrive_database_builder.h"
#include "posedrive_fake_world.h"
#include "posedrive_mirror_table.h"
#include "posedrive_pose_search_fields.h"
#include "posedrive_test_clip.h"
#include "../Modules/Library/Internal/posedrive_live_trace.h"

#include <algorithm>
#include <map>
#include <set>
#include <string_view>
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

    bool Build(const Native::Quantization quantization = Native::Quantization::Float32) {
        const std::vector<BuildClip> clips{BuildClip{slow.get(), true, 1U, {}}, BuildClip{fast.get(), true, 2U, {}}};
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
    EXPECT_LE(fields.size(), 40U) << "leaves room under the node's 64 settings for bind.* and category.*";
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
