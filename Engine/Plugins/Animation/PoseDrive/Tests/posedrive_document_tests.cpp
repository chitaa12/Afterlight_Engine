// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "posedrive_document.h"

#include "ae_file_envelope.h"
#include "animation_clip_asset.h"
#include "animation_library_asset.h"
#include "model_animations.h"
#include "posedrive_asset_clip_support.h"
#include "posedrive_document_io_support.h"

#include "posedrive_database_builder.h"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <functional>
#include <cstddef>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>

#include <gtest/gtest.h>

#include "Support/test_scratch.h"

namespace AE::PoseDrive {
namespace {

using Asset::AnimationAssetBoneTrack;
using Asset::AnimationAssetPose;
using Asset::AnimationAssetRestBone;
using Asset::AnimationClipAsset;
using Asset::AssetGuid;

#define SKIP_WITHOUT_RUST()                                  \
    if (!Native::IsAvailable()) {                            \
        GTEST_SKIP() << "the Rust core is not in this build"; \
    }

AnimationClipAsset MakeClip(const std::string& id, const float speed) {
    AnimationClipAsset clip;
    clip.clipId = id;
    clip.durationSeconds = 2.0;
    clip.conformed = true;
    clip.rest = {AnimationAssetRestBone{"Hips", -1, {0.0F, 1.0F, 0.0F}, {}, {1.0F, 1.0F, 1.0F}},
                 AnimationAssetRestBone{"LeftFoot", 0, {0.2F, -0.9F, 0.0F}, {}, {1.0F, 1.0F, 1.0F}},
                 AnimationAssetRestBone{"RightFoot", 0, {-0.2F, -0.9F, 0.0F}, {}, {1.0F, 1.0F, 1.0F}}};
    const AnimationAssetPose start{{0.0F, 1.0F, 0.0F}, {}, {1.0F, 1.0F, 1.0F}};
    const AnimationAssetPose end{{0.0F, 1.0F, 2.0F * speed}, {}, {1.0F, 1.0F, 1.0F}};
    clip.bones = {AnimationAssetBoneTrack{"Hips", {{0.0, start}, {2.0, end}}}};
    return clip;
}

PoseSchema SmallSchema() {
    PoseSchema schema;
    schema.id = "doc-schema";
    schema.sampleRate = 30.0F;
    schema.rootJoint = "Hips";
    schema.tags = {"walk", "run"};
    FeatureChannel foot;
    foot.id = "foot";
    foot.kind = ChannelKind::JointPosition;
    foot.joint = "LeftFoot";
    FeatureChannel velocity;
    velocity.id = "velocity";
    velocity.kind = ChannelKind::RootVelocity;
    schema.channels = {foot, velocity};
    return schema;
}

class SampleProbe final : public PoseClip {
public:
    SampleProbe(std::shared_ptr<const PoseClip> clip, std::function<void()> beforeSample)
        : m_clip(std::move(clip)), m_beforeSample(std::move(beforeSample)) {}
    const std::string& Id() const noexcept override { return m_clip->Id(); }
    double Duration() const noexcept override { return m_clip->Duration(); }
    bool Skeletal() const noexcept override { return m_clip->Skeletal(); }
    bool Conformed() const noexcept override { return m_clip->Conformed(); }
    const std::vector<ClipBone>& Bones() const noexcept override { return m_clip->Bones(); }
    bool SampleLocal(double time, bool loop, std::vector<LocalTransform>& out) const override {
        m_beforeSample();
        return m_clip->SampleLocal(time, loop, out);
    }

private:
    std::shared_ptr<const PoseClip> m_clip;
    std::function<void()> m_beforeSample;
};

class PoseDatabaseDocumentTest : public ::testing::Test {
protected:
    void SetUp() override {
        root = ::AE::Tests::ScratchRoot() / "posedrive_document";
        std::filesystem::remove_all(root);
        std::filesystem::create_directories(root);
        Asset::AnimationLibraryAsset library;
        library.libraryId = "moves";
        const float speeds[] = {0.5F, 1.0F, 2.0F};
        for (std::uint64_t i = 0U; i < 3U; ++i) {
            const AssetGuid guid{100U + i};
            const std::filesystem::path file = root / ("clip" + std::to_string(i) + ".aeanim");
            ASSERT_TRUE(Asset::SaveAnimationClipAsset(MakeClip("clip" + std::to_string(i), speeds[i]), file));
            files[guid.value] = file;
            library.entries.push_back(Asset::AnimationLibraryEntry{guid, "Clip" + std::to_string(i)});
        }
        libraryPath = root / "moves.aeanimlib";
        ASSERT_TRUE(Asset::SaveAnimationLibraryAsset(library, libraryPath));
        files[kLibrary] = libraryPath;
        assetPath = root / "Moves.aeposedb";
        ASSERT_TRUE(CreateStarterPoseDatabase(MakeIo(files), assetPath));
    }
    DocumentIo Resolver() const {
        return MakeIo(files);
    }
    void UseSmallSchema(PoseDatabaseDocument& document) {
        document.EditSchema([](PoseSchema& s) { s = SmallSchema(); });
    }

    static constexpr AssetId kLibrary = 500U;
    std::filesystem::path root;
    std::filesystem::path libraryPath;
    std::filesystem::path assetPath;
    std::map<std::uint64_t, std::filesystem::path> files;
};

TEST_F(PoseDatabaseDocumentTest, AStarterDatabaseIsValidAndOpens) {
    PoseDatabaseDocument document(Resolver());
    ASSERT_TRUE(document.Open(assetPath).IsOk());
    EXPECT_TRUE(document.IsOpen());
    EXPECT_EQ(document.Id(), "Moves");
    EXPECT_EQ(document.SchemaProblem(), "");
    EXPECT_EQ(document.Schema(), Api::MakeStarterSchema());
    EXPECT_TRUE(document.Clips().empty());
    EXPECT_FALSE(document.IsDirty());
    EXPECT_EQ(document.OutputPath().extension(), ".pddb");
}

// The actual Build Database command prepares a request, starts the async native build and writes a .pddb.
TEST_F(PoseDatabaseDocumentTest, StarterSchemaBuildsRetargetedAfterlightAndPelvisClipsWithoutRenamingAssets) {
    SKIP_WITHOUT_RUST();
    for (std::uint64_t i = 0U; i < 3U; ++i) {
        auto clip = MakeClip("walk-" + std::to_string(i), 1.0F);
        const std::string rootName = i == 0U ? "AE_Hips_CE" : (i == 1U ? "pelvis" : "mixamorig:Hips");
        clip.rest[0].bone = clip.bones[0].bone = rootName;
        clip.rest[1].bone = i == 0U ? "AE_Foot_LE" : (i == 1U ? "foot_l" : "mixamorig:LeftFoot");
        clip.rest[2].bone = i == 0U ? "AE_Foot_RE" : (i == 1U ? "foot_r" : "mixamorig:RightFoot");
        clip.rest.push_back(AnimationAssetRestBone{i == 0U ? "AE_Head_CE" : "Head", 0, {0,1,0}, {}, {1,1,1}});
        const auto file = root / ("retarget-" + std::to_string(i) + ".acast");
        ASSERT_TRUE(Asset::SaveAnimationClipAsset(clip, file));
        files[100U + i] = file;
    }
    PoseDatabaseDocument document(Resolver());
    ASSERT_TRUE(document.Open(assetPath).IsOk());
    ASSERT_TRUE(document.SetAnimationLibrary(kLibrary, libraryPath).IsOk());
    ASSERT_EQ(document.Schema(), Api::MakeStarterSchema());
    Api::BuildRequest plan;
    ASSERT_TRUE(document.PrepareBuild(plan).IsOk());
    auto job = Api::StartBuild(std::move(plan));
    ASSERT_NE(job, nullptr);
    job->Wait();
    Api::BuildReport report;
    ASSERT_TRUE(job->Finish(report));
    ASSERT_TRUE(report.ok) << report.message;
    PoseDatabase db;
    ASSERT_TRUE(PoseDatabase::Load(document.OutputPath(), db).IsOk());
    EXPECT_GT(db.SampleCount(), 0U);
    EXPECT_EQ(db.Clips().size(), 3U);
    EXPECT_EQ(db.SampleCount(), report.poses);
}

TEST_F(PoseDatabaseDocumentTest, CancellingAfterCookBeforeFinishKeepsThePreviousDatabase) {
    SKIP_WITHOUT_RUST();
    PoseDatabaseDocument document(Resolver());
    ASSERT_TRUE(document.Open(assetPath).IsOk());
    ASSERT_TRUE(document.SetAnimationLibrary(kLibrary, libraryPath).IsOk());
    UseSmallSchema(document);
    const auto path = document.OutputPath();
    {
        std::ofstream original(path, std::ios::binary);
        original << "previous-db";
    }
    Api::BuildRequest plan;
    ASSERT_TRUE(document.PrepareBuild(plan).IsOk());
    const auto job = Api::StartBuild(std::move(plan));
    ASSERT_NE(job, nullptr);
    job->Wait();
    ASSERT_EQ(job->Progress().state, Api::BuildState::Succeeded);
    job->Cancel();
    Api::BuildReport reported;
    ASSERT_TRUE(job->Finish(reported));
    EXPECT_FALSE(reported.ok);
    EXPECT_NE(reported.message.find("cancelled"), std::string::npos);
    EXPECT_FALSE(std::filesystem::exists(path.string() + ".tmp"));
    std::ifstream retained(path, std::ios::binary);
    std::string contents;
    std::getline(retained, contents);
    EXPECT_TRUE(contents == "previous-db") << "previous output was replaced";
}

TEST_F(PoseDatabaseDocumentTest, AClipExceptionFailsTheJobWithoutTerminatingTheEditor) {
    SKIP_WITHOUT_RUST();
    PoseDatabaseDocument document(Resolver());
    ASSERT_TRUE(document.Open(assetPath).IsOk());
    ASSERT_TRUE(document.SetAnimationLibrary(kLibrary, libraryPath).IsOk());
    UseSmallSchema(document);
    Api::BuildRequest plan;
    ASSERT_TRUE(document.PrepareBuild(plan).IsOk());
    plan.clips.front().clip = std::make_shared<SampleProbe>(plan.clips.front().clip, [] {
        throw std::runtime_error("fixture could not sample the clip");
    });
    const auto job = Api::StartBuild(std::move(plan));
    ASSERT_NE(job, nullptr);
    job->Wait();
    Api::BuildReport report;
    ASSERT_TRUE(job->Finish(report));
    EXPECT_FALSE(report.ok);
    EXPECT_NE(report.message.find("fixture could not sample the clip"), std::string::npos);
    EXPECT_FALSE(std::filesystem::exists(document.OutputPath()));
}

TEST_F(PoseDatabaseDocumentTest, DroppingTheBuildReturnsWhileTheWorkerFinishesItsCurrentStep) {
    SKIP_WITHOUT_RUST();
    using namespace std::chrono_literals;
    PoseDatabaseDocument document(Resolver());
    ASSERT_TRUE(document.Open(assetPath).IsOk());
    ASSERT_TRUE(document.SetAnimationLibrary(kLibrary, libraryPath).IsOk());
    UseSmallSchema(document);
    Api::BuildRequest plan;
    ASSERT_TRUE(document.PrepareBuild(plan).IsOk());

    std::promise<void> enteredPromise, resumePromise;
    auto entered = enteredPromise.get_future();
    const auto resume = resumePromise.get_future().share();
    std::atomic<bool> enteredOnce{false};
    plan.clips.front().clip = std::make_shared<SampleProbe>(plan.clips.front().clip, [&] {
        if (!enteredOnce.exchange(true)) enteredPromise.set_value();
        resume.wait();
    });
    auto job = Api::StartBuild(std::move(plan));
    ASSERT_NE(job, nullptr);
    if (entered.wait_for(3s) != std::future_status::ready) {
        resumePromise.set_value();
        job->Cancel();
        Api::WaitForBuilds();
        FAIL() << "The sample worker did not start.";
    }
    auto closed = std::async(std::launch::async, [owned = std::move(job)]() mutable { owned.reset(); });
    const auto status = closed.wait_for(1s);
    resumePromise.set_value();
    closed.get();
    Api::WaitForBuilds();
    EXPECT_EQ(status, std::future_status::ready);
    EXPECT_FALSE(std::filesystem::exists(document.OutputPath()));
}

TEST_F(PoseDatabaseDocumentTest, AnUpToDateCheckDoesNotSampleClipsOnTheCallerThread) {
    SKIP_WITHOUT_RUST();
    PoseDatabaseDocument document(Resolver());
    ASSERT_TRUE(document.Open(assetPath).IsOk());
    ASSERT_TRUE(document.SetAnimationLibrary(kLibrary, libraryPath).IsOk());
    UseSmallSchema(document);
    Api::BuildRequest first;
    ASSERT_TRUE(document.PrepareBuild(first).IsOk());
    auto initial = Api::StartBuild(std::move(first));
    ASSERT_NE(initial, nullptr);
    initial->Wait();
    Api::BuildReport result;
    ASSERT_TRUE(initial->Finish(result));
    ASSERT_TRUE(result.ok) << result.message;
    const auto timestamp = std::filesystem::last_write_time(document.OutputPath());

    const auto caller = std::this_thread::get_id();
    std::atomic<bool> calledOnCaller{false}, sampled{false};
    Api::BuildRequest repeat;
    ASSERT_TRUE(document.PrepareBuild(repeat).IsOk());
    repeat.skipIfCurrent = true;
    repeat.clips.front().clip = std::make_shared<SampleProbe>(repeat.clips.front().clip, [&] {
        sampled.store(true);
        if (std::this_thread::get_id() == caller) calledOnCaller.store(true);
    });
    auto check = Api::StartBuild(std::move(repeat));
    ASSERT_NE(check, nullptr);
    check->Wait();
    ASSERT_TRUE(check->Finish(result));
    EXPECT_TRUE(result.upToDate);
    EXPECT_TRUE(sampled.load());
    EXPECT_FALSE(calledOnCaller.load());
    EXPECT_EQ(std::filesystem::last_write_time(document.OutputPath()), timestamp);
}

TEST_F(PoseDatabaseDocumentTest, ConcurrentDatabaseAndSearchEditorsDoNotOverwriteSavedChanges) {
    PoseDatabaseDocument database(Resolver()), search(Resolver());
    ASSERT_TRUE(database.Open(assetPath).IsOk());
    ASSERT_TRUE(search.Open(assetPath).IsOk());
    ASSERT_TRUE(database.SetAnimationLibrary(kLibrary, libraryPath).IsOk());
    ASSERT_TRUE(database.Save().IsOk());
    UseSmallSchema(search);
    ASSERT_TRUE(search.IsDirty());
    EXPECT_EQ(search.Save().code, DocumentCode::CannotWrite);
    EXPECT_TRUE(search.IsDirty());
    PoseDatabaseDocument reopened(Resolver());
    ASSERT_TRUE(reopened.Open(assetPath).IsOk());
    EXPECT_EQ(reopened.AnimationLibrary(), kLibrary);
    EXPECT_EQ(reopened.Schema(), Api::MakeStarterSchema());
}

TEST_F(PoseDatabaseDocumentTest, EmbeddedTakeIsPresentOnlyWhenTheHostFindsIt) {
    const auto model = root / "Hero.asset";
    const std::vector meshPayload{std::byte{0}};
    ASSERT_TRUE(Asset::WriteAeFile(model, Asset::AssetKind::Mesh, meshPayload));
    ASSERT_TRUE(Asset::SaveModelAnimations(model, {MakeClip("Walk", 1.0F)}));
    files[100U] = Asset::MakeEmbeddedClipPath(model, "Walk");
    files[101U] = Asset::MakeEmbeddedClipPath(model, "Unknown");

    PoseDatabaseDocument document(Resolver());
    ASSERT_TRUE(document.Open(assetPath).IsOk());
    ASSERT_TRUE(document.SetAnimationLibrary(kLibrary, libraryPath).IsOk());
    ASSERT_EQ(document.Clips().size(), 3U);
    EXPECT_FALSE(document.Clips()[0].missing);
    EXPECT_TRUE(document.Clips()[0].metadataValid);
    EXPECT_EQ(document.Clips()[0].boneTrackCount, 1U);
    EXPECT_TRUE(document.Clips()[1].missing);
    EXPECT_FALSE(document.Clips()[1].metadataValid);
    EXPECT_FALSE(document.Clips()[2].missing);
    EXPECT_TRUE(document.Clips()[2].metadataValid);
}

TEST_F(PoseDatabaseDocumentTest, OpeningANonDatabaseFails) {
    PoseDatabaseDocument document(Resolver());
    EXPECT_EQ(document.Open(libraryPath).code, DocumentCode::CannotRead);
    EXPECT_FALSE(document.IsOpen());
}

TEST_F(PoseDatabaseDocumentTest, ALibraryGivesItsClipsAndEditsAreRemembered) {
    PoseDatabaseDocument document(Resolver());
    ASSERT_TRUE(document.Open(assetPath).IsOk());
    ASSERT_TRUE(document.SetAnimationLibrary(kLibrary, libraryPath).IsOk());
    ASSERT_EQ(document.Clips().size(), 3U);
    EXPECT_EQ(document.Clips()[1].name, "Clip1");
    EXPECT_TRUE(document.Clips()[0].enabled);
    EXPECT_FALSE(document.Clips()[0].missing);
    EXPECT_TRUE(document.Clips()[0].metadataValid);
    EXPECT_TRUE(document.Clips()[0].conformed);
    EXPECT_TRUE(document.Clips()[0].hasBones);
    EXPECT_TRUE(document.Clips()[0].hasRest);
    EXPECT_DOUBLE_EQ(document.Clips()[0].durationSeconds, 2.0);
    EXPECT_EQ(document.Clips()[0].boneTrackCount, 1U);
    EXPECT_EQ(document.Clips()[0].restBoneCount, 3U);
    EXPECT_TRUE(document.IsDirty());

    ASSERT_TRUE(document.SetClipEnabled(101U, false));
    ASSERT_TRUE(document.SetClipLooping(100U, true));
    ASSERT_TRUE(document.SetClipTags(102U, {"turn", "idle", "turn"}));
    EXPECT_EQ(document.EnabledClipCount(), 2U);
    EXPECT_EQ(document.Clips()[2].tags, (std::vector<std::string>{"idle", "turn"})) << "sorted, without repeats";
    EXPECT_FALSE(document.SetClipTags(102U, {"sprint"})) << "the schema has no such tag";
    EXPECT_FALSE(document.SetClipEnabled(999U, true));

    ASSERT_TRUE(document.Save().IsOk());
    EXPECT_FALSE(document.IsDirty());
    PoseDatabaseDocument again(Resolver());
    ASSERT_TRUE(again.Open(assetPath).IsOk());
    ASSERT_EQ(again.Clips().size(), 3U);
    EXPECT_FALSE(again.Clips()[1].enabled);
    EXPECT_TRUE(again.Clips()[0].looping);
    EXPECT_EQ(again.Clips()[2].tags, (std::vector<std::string>{"idle", "turn"}));
    EXPECT_EQ(again.AnimationLibrary(), kLibrary);
}

TEST_F(PoseDatabaseDocumentTest, BulkTagEditsPreserveMixedTagsAndUndoAsOneOperation) {
    PoseDatabaseDocument document(Resolver());
    ASSERT_TRUE(document.Open(assetPath).IsOk());
    ASSERT_TRUE(document.SetAnimationLibrary(kLibrary, libraryPath).IsOk());
    ASSERT_TRUE(document.SetClipTags(100U, {"idle"}));
    ASSERT_TRUE(document.Save().IsOk());
    EXPECT_TRUE(document.UpdateClipTags({100U, 101U}, {}, {}));
    EXPECT_FALSE(document.IsDirty());
    EXPECT_FALSE(document.UpdateClipTags({100U, 9999U}, {"turn"}, {}));
    EXPECT_FALSE(document.UpdateClipTags({100U, 101U}, {"not_declared"}, {}));
    EXPECT_FALSE(document.UpdateClipTags({100U}, {"turn"}, {"turn"}));
    EXPECT_FALSE(document.IsDirty());
    ASSERT_TRUE(document.UpdateClipTags({100U, 101U, 100U}, {"turn"}, {}));
    EXPECT_EQ(document.Clips()[0].tags, (std::vector<std::string>{"idle", "turn"}));
    EXPECT_EQ(document.Clips()[1].tags, (std::vector<std::string>{"turn"}));
    EXPECT_TRUE(document.Clips()[2].tags.empty());
    ASSERT_TRUE(document.Undo());
    EXPECT_FALSE(document.IsDirty());
    ASSERT_TRUE(document.Redo());
    ASSERT_TRUE(document.UpdateClipTags({100U, 101U}, {}, {"idle"}));
    ASSERT_TRUE(document.Save().IsOk());
    PoseDatabaseDocument reopened(Resolver());
    ASSERT_TRUE(reopened.Open(assetPath).IsOk());
    EXPECT_EQ(reopened.Clips()[0].tags, (std::vector<std::string>{"turn"}));
    EXPECT_EQ(reopened.Clips()[1].tags, (std::vector<std::string>{"turn"}));
}

TEST_F(PoseDatabaseDocumentTest, AnUnreadableLibraryChangesNothing) {
    PoseDatabaseDocument document(Resolver());
    ASSERT_TRUE(document.Open(assetPath).IsOk());
    EXPECT_EQ(document.SetAnimationLibrary(kLibrary, root / "nope.aeanimlib").code, DocumentCode::LibraryUnreadable);
    EXPECT_EQ(document.AnimationLibrary(), 0U);
    EXPECT_FALSE(document.IsDirty());
    EXPECT_FALSE(document.CanUndo());
}

TEST_F(PoseDatabaseDocumentTest, UndoAndRedoWalkTheEdits) {
    PoseDatabaseDocument document(Resolver());
    ASSERT_TRUE(document.Open(assetPath).IsOk());
    ASSERT_TRUE(document.SetAnimationLibrary(kLibrary, libraryPath).IsOk());
    ASSERT_TRUE(document.SetClipEnabled(100U, false));
    ASSERT_TRUE(document.SetQuantization("float16"));
    EXPECT_EQ(document.Quantization(), "float16");
    EXPECT_TRUE(document.Undo());
    EXPECT_EQ(document.Quantization(), "float32");
    EXPECT_TRUE(document.Undo());
    EXPECT_TRUE(document.Clips()[0].enabled);
    EXPECT_TRUE(document.Redo());
    EXPECT_FALSE(document.Clips()[0].enabled);
    ASSERT_TRUE(document.SetIndex("vp"));
    EXPECT_FALSE(document.CanRedo()) << "a new edit drops the redo steps";
    EXPECT_TRUE(document.Undo());
    EXPECT_TRUE(document.Undo());
    EXPECT_TRUE(document.Undo());
    EXPECT_FALSE(document.Undo());
    EXPECT_FALSE(document.IsDirty()) << "back at the saved state";
}

TEST_F(PoseDatabaseDocumentTest, RefusesAnUnknownQuantizationOrIndex) {
    PoseDatabaseDocument document(Resolver());
    ASSERT_TRUE(document.Open(assetPath).IsOk());
    EXPECT_FALSE(document.SetQuantization("double"));
    EXPECT_FALSE(document.SetIndex("hnsw"));
    EXPECT_FALSE(document.IsDirty());
}

TEST_F(PoseDatabaseDocumentTest, ASchemaEditIsKeptEvenWhenItIsNotValidYetButIsNotSaved) {
    PoseDatabaseDocument document(Resolver());
    ASSERT_TRUE(document.Open(assetPath).IsOk());
    document.EditSchema([](PoseSchema& s) { s.channels.clear(); });
    EXPECT_NE(document.SchemaProblem(), "");
    EXPECT_TRUE(document.IsDirty());
    EXPECT_EQ(document.Save().code, DocumentCode::InvalidSchema);
    PoseDatabaseDocument disk(Resolver());
    ASSERT_TRUE(disk.Open(assetPath).IsOk());
    EXPECT_EQ(disk.Schema(), Api::MakeStarterSchema()) << "the file is untouched";
    EXPECT_TRUE(document.Undo());
    EXPECT_EQ(document.SchemaProblem(), "");
}

TEST_F(PoseDatabaseDocumentTest, AClipsRequirementsAreKeptCheckedAndSaved) {
    PoseDatabaseDocument document(Resolver());
    ASSERT_TRUE(document.Open(assetPath).IsOk());
    ASSERT_TRUE(document.SetAnimationLibrary(kLibrary, libraryPath).IsOk());
    ASSERT_TRUE(document.SetClipRequirements(101U, {"env.wallDistance=0.2..1.0", "env.obstacleHeight=0.5..1.4"}));
    EXPECT_FALSE(document.SetClipRequirements(101U, {"env.wallDistance"})) << "not name=range";
    EXPECT_FALSE(document.SetClipRequirements(101U, {"env.wallDistance=2..1"})) << "min above max";
    EXPECT_FALSE(document.SetClipRequirements(999U, {"env.slope=0..5"})) << "no such clip";
    EXPECT_FALSE(document.SetClipRequirements(101U, std::vector<std::string>(kMaximumRuleRequirements + 1U, "env.slope=0..5")));
    EXPECT_EQ(document.Clips()[1].requirements.size(), 2U) << "a refused edit changes nothing";
    ASSERT_TRUE(document.Save().IsOk());
    PoseDatabaseDocument again(Resolver());
    ASSERT_TRUE(again.Open(assetPath).IsOk());
    ASSERT_TRUE(again.SetAnimationLibrary(kLibrary, libraryPath).IsOk());
    EXPECT_EQ(again.Clips()[1].requirements, (std::vector<std::string>{"env.wallDistance=0.2..1.0", "env.obstacleHeight=0.5..1.4"}));
    EXPECT_TRUE(again.Clips()[0].requirements.empty());
    EXPECT_TRUE(document.Undo());
    EXPECT_TRUE(document.Clips()[1].requirements.empty());
}

TEST(PoseDriveDocumentFile, AFileWithoutRequirementsStillLoadsAndABadOneDoesNot) {
    PoseDatabaseFile file;
    file.databaseId = "db";
    file.clipRules = {ClipRule{5U, true, false, {}, {}}};
    const std::string plain = SerializePoseDatabaseFile(file);
    EXPECT_EQ(plain.find("requires"), std::string::npos) << "nothing written when there are none";
    PoseDatabaseFile read;
    ASSERT_TRUE(ParsePoseDatabaseFile(plain, read));
    EXPECT_TRUE(read.clipRules[0].requirements.empty());

    file.clipRules[0].requirements = {"env.dropAhead=0.5..3"};
    ASSERT_TRUE(ParsePoseDatabaseFile(SerializePoseDatabaseFile(file), read));
    EXPECT_EQ(read.clipRules[0].requirements, file.clipRules[0].requirements);

    file.clipRules[0].requirements = {"nonsense"};
    EXPECT_FALSE(IsPoseDatabaseFileValid(file));
    EXPECT_FALSE(ParsePoseDatabaseFile(SerializePoseDatabaseFile(file), read));
}

TEST_F(PoseDatabaseDocumentTest, MovementCategoriesAreKeptCheckedUndoneAndSaved) {
    PoseDatabaseDocument document(Resolver());
    ASSERT_TRUE(document.Open(assetPath).IsOk());
    EXPECT_TRUE(document.Categories().empty());
    ASSERT_TRUE(document.SetCategories({{"walk", "speed=0..1; tags=locomotion"}, {"slide", "param.sliding=1; tags=loop"}}));
    EXPECT_FALSE(document.SetCategories({{"a", "speed=0..1; tags=idle"}, {"a", "speed=1..2; tags=idle"}})) << "an id twice";
    EXPECT_FALSE(document.SetCategories({{"bad", "speed=fast"}})) << "text that cannot be read";
    EXPECT_FALSE(document.SetCategories({{"", "speed=0..1; tags=idle"}})) << "no id";
    EXPECT_EQ(document.Categories().size(), 2U) << "a refused edit changes nothing";
    EXPECT_EQ(document.CategoryProblem("walk"), "");
    ASSERT_TRUE(document.SetCategories({{"walk", "speed=0..1; tags=locomotion"}, {"ghost", "speed=0..1; tags=nope"}, {"empty", "speed=0..1"}}));
    EXPECT_NE(document.CategoryProblem("ghost").find("nope"), std::string::npos);
    EXPECT_NE(document.CategoryProblem("empty"), "");
    ASSERT_TRUE(document.Save().IsOk());
    PoseDatabaseDocument again(Resolver());
    ASSERT_TRUE(again.Open(assetPath).IsOk());
    EXPECT_EQ(again.Categories(), document.Categories());
    EXPECT_TRUE(document.Undo());
    EXPECT_EQ(document.Categories().size(), 2U);
    EXPECT_EQ(document.Categories()[1].id, "slide");
}

TEST(PoseDriveDocumentFile, CategoriesRoundTripAndAFileWithoutThemStillLoads) {
    PoseDatabaseFile file;
    file.databaseId = "db";
    const std::string plain = SerializePoseDatabaseFile(file);
    EXPECT_EQ(plain.find("movement"), std::string::npos) << "nothing written when there are none";
    PoseDatabaseFile read;
    ASSERT_TRUE(ParsePoseDatabaseFile(plain, read));
    EXPECT_TRUE(read.categories.empty());
    file.categories = {{"walk", "speed=0..1; tags=walk"}};
    ASSERT_TRUE(ParsePoseDatabaseFile(SerializePoseDatabaseFile(file), read));
    EXPECT_EQ(read.categories, file.categories);
    file.categories = {{"walk", "speed=oops"}};
    EXPECT_FALSE(IsPoseDatabaseFileValid(file));
    EXPECT_FALSE(ParsePoseDatabaseFile(SerializePoseDatabaseFile(file), read));
}

TEST_F(PoseDatabaseDocumentTest, RemovingATagTakesItOffTheClips) {
    PoseDatabaseDocument document(Resolver());
    ASSERT_TRUE(document.Open(assetPath).IsOk());
    ASSERT_TRUE(document.SetAnimationLibrary(kLibrary, libraryPath).IsOk());
    ASSERT_TRUE(document.SetClipTags(100U, {"idle", "turn"}));
    document.EditSchema([](PoseSchema& s) { std::erase(s.tags, std::string{"idle"}); });
    EXPECT_EQ(document.Clips()[0].tags, (std::vector<std::string>{"turn"}));
    EXPECT_TRUE(document.Undo());
    EXPECT_EQ(document.Clips()[0].tags, (std::vector<std::string>{"idle", "turn"}));
}

TEST_F(PoseDatabaseDocumentTest, CopiesAndMirrorPairsAreKeptCheckedUndoneAndSaved) {
    PoseDatabaseDocument document(Resolver());
    ASSERT_TRUE(document.Open(assetPath).IsOk());
    ASSERT_TRUE(document.SetAnimationLibrary(kLibrary, libraryPath).IsOk());
    EXPECT_EQ(document.BuiltClipCount(), 3U);
    ASSERT_TRUE(document.SetClipMirrored(100U, true));
    ASSERT_TRUE(document.SetClipTimeWarps(100U, {0.5F, 2.0F}));
    EXPECT_EQ(document.BuiltClipCount(), 3U + 5U) << "clip 0: itself, two warped, its mirror and the mirror's two warped = 6; the others 1 each";
    EXPECT_FALSE(document.SetClipTimeWarps(100U, {1.0F})) << "1 is the clip itself";
    EXPECT_FALSE(document.SetClipTimeWarps(100U, {0.1F})) << "under 0.25";
    EXPECT_FALSE(document.SetClipTimeWarps(100U, {5.0F})) << "over 4";
    EXPECT_FALSE(document.SetClipTimeWarps(100U, {2.0F, 2.0F})) << "twice";
    EXPECT_FALSE(document.SetClipTimeWarps(100U, {0.5F, 0.75F, 1.5F, 2.0F, 3.0F})) << "five";
    EXPECT_FALSE(document.SetClipTimeWarps(999U, {2.0F})) << "no such clip";
    EXPECT_FALSE(document.SetClipMirrored(999U, true));
    EXPECT_EQ(document.Clips()[0].timeWarps, (std::vector<float>{0.5F, 2.0F})) << "a refused edit changes nothing";
    EXPECT_NE(document.SetMirror("y", {}), "");
    EXPECT_NE(document.SetMirror("x", {{"LeftFoot", "LeftFoot"}}), "") << "a joint with itself";
    EXPECT_NE(document.SetMirror("x", {{"LeftFoot", "RightFoot"}, {"RightFoot", "LeftHand"}}), "") << "a joint in two pairs";
    EXPECT_NE(document.SetMirror("x", {{"", "RightFoot"}}), "") << "no name";
    EXPECT_EQ(document.SetMirror("z", {{"LeftFoot", "RightFoot"}}), "");
    EXPECT_EQ(document.MirrorAxis(), "z");
    ASSERT_TRUE(document.Save().IsOk());

    PoseDatabaseDocument again(Resolver());
    ASSERT_TRUE(again.Open(assetPath).IsOk());
    ASSERT_TRUE(again.SetAnimationLibrary(kLibrary, libraryPath).IsOk());
    EXPECT_TRUE(again.Clips()[0].mirrored);
    EXPECT_EQ(again.Clips()[0].timeWarps, (std::vector<float>{0.5F, 2.0F}));
    EXPECT_FALSE(again.Clips()[1].mirrored);
    EXPECT_EQ(again.MirrorAxis(), "z");
    EXPECT_EQ(again.MirrorPairs(), (std::vector<std::pair<std::string, std::string>>{{"LeftFoot", "RightFoot"}}));

    EXPECT_TRUE(document.Undo());   // the pairs
    EXPECT_TRUE(document.MirrorPairs().empty());
    EXPECT_EQ(document.MirrorAxis(), "x");
    EXPECT_TRUE(document.Undo());   // the speeds
    EXPECT_TRUE(document.Clips()[0].timeWarps.empty());
    EXPECT_TRUE(document.Undo());   // the mirrored copy
    EXPECT_FALSE(document.Clips()[0].mirrored);
}

TEST(PoseDriveDocumentFile, AFileWithNoCopiesLoadsAndABadMirrorDoesNot) {
    PoseDatabaseFile file;
    file.databaseId = "plain";
    file.schemaJson = SerializePoseSchema(Api::MakeStarterSchema());
    file.clipRules = {ClipRule{7U, true, false, {}, {}, true, {0.5F}}};
    file.mirrorPairs = {{"LeftHand", "RightHand"}};
    PoseDatabaseFile back;
    ASSERT_TRUE(ParsePoseDatabaseFile(SerializePoseDatabaseFile(file), back));
    EXPECT_EQ(back, file);
    PoseDatabaseFile plain;
    plain.databaseId = "plain";
    plain.schemaJson = file.schemaJson;
    const std::string text = SerializePoseDatabaseFile(plain);
    EXPECT_EQ(text.find("mirror"), std::string::npos) << "none is not written";
    EXPECT_TRUE(ParsePoseDatabaseFile(text, back));
    PoseDatabaseFile bad = file;
    bad.mirrorAxis = "y";
    EXPECT_FALSE(IsPoseDatabaseFileValid(bad));
    bad = file;
    bad.clipRules[0].timeWarps = {1.0F};
    EXPECT_FALSE(IsPoseDatabaseFileValid(bad));
    bad = file;
    bad.mirrorPairs = {{"A", "B"}, {"B", "C"}};
    EXPECT_FALSE(IsPoseDatabaseFileValid(bad));
}

TEST_F(PoseDatabaseDocumentTest, AMirroredCopyNeedsPairsAndTheRequestCarriesTheCopies) {
    PoseDatabaseDocument document(Resolver());
    ASSERT_TRUE(document.Open(assetPath).IsOk());
    ASSERT_TRUE(document.SetAnimationLibrary(kLibrary, libraryPath).IsOk());
    ASSERT_TRUE(document.SetClipMirrored(101U, true));
    ASSERT_TRUE(document.SetClipTimeWarps(101U, {2.0F}));
    Api::BuildRequest plan;
    const DocumentResult refused = document.PrepareBuild(plan);
    EXPECT_EQ(refused.code, DocumentCode::NoMirrorPairs);
    EXPECT_NE(refused.message.find("Clip1"), std::string::npos);
    ASSERT_EQ(document.SetMirror("z", {{"LeftFoot", "RightFoot"}}), "");
    ASSERT_TRUE(document.PrepareBuild(plan).IsOk());
    EXPECT_EQ(plan.mirrorAxis, "z");
    EXPECT_EQ(plan.mirrorPairs.size(), 1U);
    ASSERT_EQ(plan.clips.size(), 3U);
    EXPECT_FALSE(plan.clips[0].addMirrored);
    EXPECT_TRUE(plan.clips[1].addMirrored);
    EXPECT_EQ(plan.clips[1].timeWarps, (std::vector<float>{2.0F}));
}

TEST_F(PoseDatabaseDocumentTest, TheCopiesAreBuiltIntoTheDatabase) {
    SKIP_WITHOUT_RUST();
    PoseDatabaseDocument document(Resolver());
    ASSERT_TRUE(document.Open(assetPath).IsOk());
    UseSmallSchema(document);
    ASSERT_TRUE(document.SetAnimationLibrary(kLibrary, libraryPath).IsOk());
    ASSERT_TRUE(document.SetClipMirrored(100U, true));
    ASSERT_TRUE(document.SetClipTimeWarps(100U, {2.0F}));
    ASSERT_EQ(document.SetMirror("x", {{"LeftFoot", "RightFoot"}}), "");
    Api::BuildRequest plan;
    ASSERT_TRUE(document.PrepareBuild(plan).IsOk());
    const auto job = Api::StartBuild(std::move(plan));
    ASSERT_NE(job, nullptr);
    job->Wait();
    Api::BuildReport report;
    ASSERT_TRUE(job->Finish(report));
    ASSERT_TRUE(report.ok) << report.message;
    PoseDatabase database;
    ASSERT_TRUE(PoseDatabase::Load(document.OutputPath(), database).IsOk());
    EXPECT_EQ(database.Clips().size(), document.BuiltClipCount()) << "clip 0, its 2x copy, its mirror and the mirror's 2x copy, and two plain clips";
    std::size_t mirrored = 0U;
    std::size_t doubled = 0U;
    for (const DatabaseClip& clip : database.Clips()) {
        mirrored += clip.mirrored ? 1U : 0U;
        doubled += clip.speed == 2.0F ? 1U : 0U;
    }
    EXPECT_EQ(mirrored, 2U);
    EXPECT_EQ(doubled, 2U);
}

TEST_F(PoseDatabaseDocumentTest, ABuildNeedsALibrarySomeClipsAndAValidSchema) {
    PoseDatabaseDocument document(Resolver());
    ASSERT_TRUE(document.Open(assetPath).IsOk());
    Api::BuildRequest plan;
    EXPECT_EQ(document.PrepareBuild(plan).code, DocumentCode::NoLibrary);
    ASSERT_TRUE(document.SetAnimationLibrary(kLibrary, libraryPath).IsOk());
    ASSERT_TRUE(document.SetAllClipsEnabled(false));
    EXPECT_EQ(document.PrepareBuild(plan).code, DocumentCode::NoClips);
    ASSERT_TRUE(document.SetAllClipsEnabled(true));
    document.EditSchema([](PoseSchema& s) { s.rootJoint.clear(); });
    EXPECT_EQ(document.PrepareBuild(plan).code, DocumentCode::InvalidSchema);
    EXPECT_TRUE(document.Undo());
    EXPECT_TRUE(document.PrepareBuild(plan).IsOk());
    EXPECT_EQ(plan.clips.size(), 3U);
}

TEST_F(PoseDatabaseDocumentTest, BuildFailureNamesTheSubmittedClipAndExplainsHowToFixIt) {
    SKIP_WITHOUT_RUST();
    auto bad = MakeClip("source-name", 1.0F);
    bad.conformed = false;
    ASSERT_TRUE(Asset::SaveAnimationClipAsset(bad, files[101U]));
    PoseDatabaseDocument document(Resolver());
    ASSERT_TRUE(document.Open(assetPath).IsOk());
    ASSERT_TRUE(document.SetAnimationLibrary(kLibrary, libraryPath).IsOk());
    UseSmallSchema(document);
    Api::BuildRequest plan;
    ASSERT_TRUE(document.PrepareBuild(plan).IsOk());
    auto job = Api::StartBuild(std::move(plan));
    ASSERT_NE(job, nullptr);
    job->Wait();
    Api::BuildReport report;
    ASSERT_TRUE(job->Finish(report));
    EXPECT_FALSE(report.ok);
    EXPECT_TRUE(report.message.starts_with("Clip1:")) << report.message;
    EXPECT_NE(report.message.find("Retarget"), std::string::npos);
    EXPECT_FALSE(std::filesystem::exists(document.OutputPath()));
}

TEST_F(PoseDatabaseDocumentTest, AMissingClipFileIsReportedWhenBuilding) {
    files.erase(101U);
    PoseDatabaseDocument document(Resolver());
    ASSERT_TRUE(document.Open(assetPath).IsOk());
    ASSERT_TRUE(document.SetAnimationLibrary(kLibrary, libraryPath).IsOk());
    EXPECT_TRUE(document.Clips()[1].missing);
    Api::BuildRequest plan;
    const DocumentResult result = document.PrepareBuild(plan);
    EXPECT_EQ(result.code, DocumentCode::ClipUnreadable);
    EXPECT_NE(result.message.find("Clip1"), std::string::npos);
    ASSERT_TRUE(document.SetClipEnabled(101U, false));
    EXPECT_TRUE(document.PrepareBuild(plan).IsOk()) << "a switched off clip is not read";
}

TEST_F(PoseDatabaseDocumentTest, TheTagsOfAClipReachTheBuiltDatabase) {
    SKIP_WITHOUT_RUST();
    PoseDatabaseDocument document(Resolver());
    ASSERT_TRUE(document.Open(assetPath).IsOk());
    UseSmallSchema(document);
    ASSERT_TRUE(document.SetAnimationLibrary(kLibrary, libraryPath).IsOk());
    ASSERT_TRUE(document.SetClipTags(100U, {"walk"}));
    ASSERT_TRUE(document.SetClipTags(102U, {"run"}));
    ASSERT_TRUE(document.SetClipLooping(102U, true));
    ASSERT_TRUE(document.SetIndex("vp"));
    ASSERT_TRUE(document.SetQuantization("float16"));
    Api::BuildRequest plan;
    ASSERT_TRUE(document.PrepareBuild(plan).IsOk());

    const auto job = Api::StartBuild(std::move(plan));
    ASSERT_NE(job, nullptr);
    job->Wait();
    Api::BuildReport report;
    ASSERT_TRUE(job->Finish(report));
    ASSERT_TRUE(report.ok) << report.message;
    PoseDatabase database;
    ASSERT_TRUE(PoseDatabase::Load(document.OutputPath(), database).IsOk());
    EXPECT_EQ(report.poses, database.SampleCount());
    EXPECT_EQ(database.Info().quantization, Native::Quantization::Float16);
    EXPECT_EQ(database.Clips().size(), 3U);
    EXPECT_EQ(database.Clips()[0].id, "Clip0@100") << "a built clip is known by its name and its asset";
    EXPECT_EQ(ParseBuiltClipId(database.Clips()[2].id), std::optional<AssetId>{102U});
    EXPECT_TRUE(database.Clips()[2].looping);
    bool sawWalk = false;
    bool sawRun = false;
    for (std::uint32_t row = 0U; row < database.SampleCount(); ++row) {
        const DatabaseSample sample = database.Sample(row);
        sawWalk = sawWalk || (sample.clip == 0U && sample.tags == 1U);
        sawRun = sawRun || (sample.clip == 2U && sample.tags == 2U);
    }
    EXPECT_TRUE(sawWalk);
    EXPECT_TRUE(sawRun);

    EXPECT_FALSE(std::filesystem::exists(document.OutputPath().string() + ".tmp"));
}

TEST(PoseSchemaDocument, StandaloneAssetPersistsValidEditsAndUndo) {
    std::map<std::string, std::string> assets;
    DocumentIo io;
    io.read = [&](const std::string& path, const std::uint32_t kind) -> std::optional<std::string> {
        if (kind != kPoseSchemaKind) return std::nullopt;
        const auto found = assets.find(path);
        return found == assets.end() ? std::nullopt : std::optional<std::string>{found->second};
    };
    io.write = [&](const std::string& path, const std::uint32_t kind, const std::string& payload) {
        if (kind != kPoseSchemaKind) return false;
        assets[path] = payload;
        return true;
    };
    const std::filesystem::path path = "Humanoid_Locomotion.asset";
    EXPECT_FALSE(CreateStarterPoseSchema(io, "Humanoid_Locomotion.aesc"));
    EXPECT_TRUE(assets.empty());
    ASSERT_TRUE(CreateStarterPoseSchema(io, path));
    PoseSchemaDocument document(io);
    ASSERT_TRUE(document.Open(path).IsOk());
    EXPECT_FALSE(document.IsDirty());
    EXPECT_TRUE(document.Validation().IsValid());
    document.Edit([](PoseSchema& schema) { schema.sampleRate = 60.0F; });
    EXPECT_TRUE(document.IsDirty());
    ASSERT_TRUE(document.Save().IsOk());
    EXPECT_FALSE(document.IsDirty());
    EXPECT_TRUE(document.Undo());
    EXPECT_EQ(document.Schema().sampleRate, 30.0F);
    EXPECT_TRUE(document.Redo());
    EXPECT_EQ(document.Schema().sampleRate, 60.0F);
    PoseSchemaDocument reopened(io);
    ASSERT_TRUE(reopened.Open(path).IsOk());
    EXPECT_EQ(reopened.Schema().sampleRate, 60.0F);
}

TEST(PoseSchemaDocument, RenamingAChannelPreservesGroupLinksAndCannotOverwriteASibling) {
    std::string payload;
    DocumentIo io;
    io.write = [&](const std::string&, std::uint32_t kind, const std::string& text) {
        if (kind != kPoseSchemaKind) return false;
        payload = text; return true;
    };
    io.read = [&](const std::string&, std::uint32_t kind) -> std::optional<std::string> {
        return kind == kPoseSchemaKind ? std::optional<std::string>(payload) : std::nullopt;
    };
    const std::filesystem::path path = "Grouped.asset";
    ASSERT_TRUE(CreateStarterPoseSchema(io, path));
    PoseSchemaDocument document(io);
    ASSERT_TRUE(document.Open(path).IsOk());
    ASSERT_GE(document.Schema().channels.size(), 2U);
    const auto originalId = document.Schema().channels[0].id;
    document.Edit([&](PoseSchema& s) { s.groups = {{"trajectory", 0.5F, {originalId}}}; });
    ASSERT_TRUE(document.Save().IsOk());
    auto channel = document.Schema().channels[0];
    channel.id = document.Schema().channels[1].id;
    EXPECT_FALSE(document.SetChannel(0, channel).IsOk());
    EXPECT_FALSE(document.SetChannel(-1, channel).IsOk());
    EXPECT_FALSE(document.IsDirty());
    channel.id = "new_channel";
    ASSERT_TRUE(document.SetChannel(0, channel).IsOk());
    EXPECT_EQ(document.Schema().groups[0].channels[0], channel.id);
    ASSERT_TRUE(document.Undo());
    EXPECT_EQ(document.Schema().channels[0].id, originalId);
    EXPECT_EQ(document.Schema().groups[0].channels[0], originalId);
    ASSERT_TRUE(document.Redo());
    ASSERT_TRUE(document.Save().IsOk());
    PoseSchemaDocument reopened(io);
    ASSERT_TRUE(reopened.Open(path).IsOk());
    EXPECT_EQ(reopened.Schema(), document.Schema());
}

TEST(PoseSchemaDocument, InvalidSchemaCannotBeSavedAndCanBeUndone) {
    std::map<std::string, std::string> assets;
    DocumentIo io;
    io.read = [&](const std::string& path, const std::uint32_t kind) -> std::optional<std::string> {
        const auto found = assets.find(path);
        return kind == kPoseSchemaKind && found != assets.end() ? std::optional<std::string>{found->second} : std::nullopt;
    };
    io.write = [&](const std::string& path, const std::uint32_t kind, const std::string& payload) {
        if (kind != kPoseSchemaKind) return false;
        assets[path] = payload;
        return true;
    };
    const std::filesystem::path path = "InvalidTest.asset";
    ASSERT_TRUE(CreateStarterPoseSchema(io, path));
    PoseSchemaDocument document(io);
    ASSERT_TRUE(document.Open(path).IsOk());
    document.Edit([](PoseSchema& schema) { schema.rootJoint.clear(); });
    EXPECT_FALSE(document.Validation().IsValid());
    EXPECT_EQ(document.Save().code, DocumentCode::InvalidSchema);
    EXPECT_TRUE(document.Undo());
    EXPECT_TRUE(document.Validation().IsValid());
    EXPECT_TRUE(document.Save().IsOk());
}


TEST_F(PoseDatabaseDocumentTest, ADatabaseCanReferenceAReusableSchemaAndLegacyEditingForksIt) {
    const std::filesystem::path schemaPath = root / "Humanoid.asset";
    ASSERT_TRUE(CreateStarterPoseSchema(Resolver(), schemaPath));
    constexpr AssetId schemaGuid = 700U;
    files[schemaGuid] = schemaPath;

    PoseDatabaseDocument document(Resolver());
    ASSERT_TRUE(document.Open(assetPath).IsOk());
    ASSERT_TRUE(document.SetSchemaAsset(schemaGuid, schemaPath).IsOk());
    EXPECT_EQ(document.SchemaAsset(), schemaGuid);
    EXPECT_TRUE(document.IsDirty());
    ASSERT_TRUE(document.Save().IsOk());

    PoseDatabaseDocument reopened(Resolver());
    ASSERT_TRUE(reopened.Open(assetPath).IsOk());
    EXPECT_EQ(reopened.SchemaAsset(), schemaGuid);
    EXPECT_EQ(reopened.Schema(), Api::MakeStarterSchema());

    reopened.EditSchema([](PoseSchema& schema) { schema.sampleRate = 60.0F; });
    EXPECT_EQ(reopened.SchemaAsset(), 0U);
    ASSERT_TRUE(reopened.Save().IsOk());
    PoseDatabaseFile stored;
    const auto payload = Resolver().read(PathToUtf8(assetPath), kPoseDatabaseKind);
    ASSERT_TRUE(payload.has_value());
    ASSERT_TRUE(ParsePoseDatabaseFile(*payload, stored));
    EXPECT_EQ(stored.schemaAsset, 0U);
    EXPECT_FALSE(stored.schemaJson.empty());
}

TEST(PoseDriveDocumentFile, SchemaAssetReferenceRoundTripsWithoutEmbeddedSchema) {
    PoseDatabaseFile file;
    file.databaseId = "shared";
    file.schemaAsset = 77U;
    PoseDatabaseFile parsed;
    ASSERT_TRUE(ParsePoseDatabaseFile(SerializePoseDatabaseFile(file), parsed));
    EXPECT_EQ(parsed.schemaAsset, 77U);
    EXPECT_TRUE(parsed.schemaJson.empty());
    file.schemaJson = SerializePoseSchema(Api::MakeStarterSchema());
    EXPECT_FALSE(IsPoseDatabaseFileValid(file));
}


} // namespace
} // namespace AE::PoseDrive
