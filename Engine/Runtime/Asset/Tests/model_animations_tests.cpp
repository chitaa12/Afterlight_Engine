// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#include <gtest/gtest.h>

#include "animation_clip_asset.h"
#include "mesh_asset.h"
#include "ae_file_envelope.h"
#include "model_payload_reader.h"
#include <cstring>
#include <fstream>
#include "model_animations.h"

#include <filesystem>
#include <string>

namespace AE::Asset {
namespace {

[[nodiscard]] MeshAsset Triangle() {
    MeshAsset mesh;
    mesh.vertices = {
        MeshVertex{Math::Vector3{0.0F, 0.0F, 0.0F}, Math::Vector3{0.0F, 1.0F, 0.0F}, 0.0F, 0.0F},
        MeshVertex{Math::Vector3{1.0F, 0.0F, 0.0F}, Math::Vector3{0.0F, 1.0F, 0.0F}, 1.0F, 0.0F},
        MeshVertex{Math::Vector3{0.0F, 1.0F, 0.0F}, Math::Vector3{0.0F, 1.0F, 0.0F}, 0.0F, 1.0F},
    };
    mesh.indices = {0, 1, 2};
    mesh.localBounds = Math::Aabb{Math::Vector3{0.0F, 0.0F, 0.0F}, Math::Vector3{1.0F, 1.0F, 0.0F}};
    return mesh;
}

[[nodiscard]] AnimationClipAsset Take(const std::string& name, const double seconds) {
    AnimationClipAsset clip;
    clip.clipId = name;
    clip.durationSeconds = seconds;
    AnimationAssetBoneTrack track;
    track.bone = "Hips";
    for (int i = 0; i <= 4; ++i) {
        AnimationAssetSample sample;
        sample.timeSeconds = seconds * i / 4.0;
        sample.pose.position = Math::Vector3{0.0F, static_cast<float>(i) * 0.1F, 0.0F};
        track.samples.push_back(sample);
    }
    clip.bones.push_back(track);
    return clip;
}

TEST(ModelAnimationsTest, TakesLiveInTheModelAndReadByTheirPath) {
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "ae_model_takes_test";
    std::filesystem::create_directories(dir);
    const std::filesystem::path model = dir / "Hero.asset";
    ASSERT_TRUE(SaveMeshAsset(Triangle(), model));
    EXPECT_TRUE(ListModelAnimations(model).empty()) << "a model saved before takes has none";

    ASSERT_TRUE(SaveModelAnimations(model, {Take("Walk", 1.0), Take("Run", 0.5)}));
    const std::vector<ModelAnimationEntry> takes = ListModelAnimations(model);
    ASSERT_EQ(takes.size(), 2U);
    EXPECT_EQ(takes[0].name, "Walk");
    EXPECT_EQ(takes[1].name, "Run");
    EXPECT_DOUBLE_EQ(takes[1].durationSeconds, 0.5);

    // A static mesh followed by takes still reads as itself.
    MeshAsset mesh;
    ASSERT_TRUE(LoadMeshAsset(model, mesh));
    EXPECT_EQ(mesh.vertices.size(), 3U);
    EXPECT_TRUE(mesh.joints.empty());

    // "Hero.asset#Run" is a clip like any file.
    AnimationClipAsset run;
    ASSERT_TRUE(LoadAnimationClipAsset(MakeEmbeddedClipPath(model, "Run"), run));
    EXPECT_EQ(run.clipId, "Run");
    ASSERT_EQ(run.bones.size(), 1U);
    EXPECT_EQ(run.bones[0].samples.size(), 5U);
    const AnimationClipSummary summary = InspectAnimationClipFileSummary(MakeEmbeddedClipPath(model, "Run"));
    ASSERT_TRUE(summary.valid);
    EXPECT_DOUBLE_EQ(summary.durationSeconds, 0.5);
    EXPECT_EQ(summary.boneTrackCount, 1U);
    EXPECT_FALSE(InspectAnimationClipFileSummary(MakeEmbeddedClipPath(model, "Jump")).valid);
    AnimationClipAsset missing;
    EXPECT_FALSE(LoadAnimationClipAsset(MakeEmbeddedClipPath(model, "Jump"), missing));

    // The mesh written again keeps its takes; replacing them replaces them.
    ASSERT_TRUE(SaveMeshAsset(Triangle(), model));
    EXPECT_EQ(ListModelAnimations(model).size(), 2U);
    ASSERT_TRUE(LoadAnimationClipAsset(MakeEmbeddedClipPath(model, "Walk"), run));
    ASSERT_TRUE(SaveModelAnimations(model, {Take("Idle", 2.0)}));
    ASSERT_EQ(ListModelAnimations(model).size(), 1U);
    EXPECT_EQ(ListModelAnimations(model)[0].name, "Idle");
    ASSERT_TRUE(SaveModelAnimations(model, {}));
    EXPECT_TRUE(ListModelAnimations(model).empty());
    ASSERT_TRUE(LoadMeshAsset(model, mesh));

    std::filesystem::path file;
    std::string take;
    EXPECT_TRUE(SplitEmbeddedClipPath(MakeEmbeddedClipPath(model, "A Take"), file, take));
    EXPECT_EQ(take, "A Take");
    EXPECT_EQ(file, model);
    EXPECT_FALSE(SplitEmbeddedClipPath(dir / "Walk.acast", file, take));
    std::filesystem::remove_all(dir);
}

TEST(ModelAnimationsTest, PlacementReadsOnlyGeometryAndOneTakeCanBeInspectedIndependently) {
    const auto path = std::filesystem::temp_directory_path() / "ae_takes_geometry_range_test.asset";
    ASSERT_TRUE(SaveMeshAsset(Triangle(), path));
    const auto geometry = ReadAeFile(path);
    ASSERT_TRUE(geometry.has_value());
    ASSERT_TRUE(SaveModelAnimations(path, {Take("Walk", 0.5), Take("Run", 2.0)}, 81));
    std::vector<std::byte> loaded;
    ASSERT_TRUE(ReadModelGeometryPayload(path, loaded));
    EXPECT_EQ(loaded, geometry->second);
    EXPECT_EQ(ReadModelAnimationStamp(path), 81U);
    const auto summary = InspectAnimationClipFileSummary(MakeEmbeddedClipPath(path, "Run"));
    EXPECT_DOUBLE_EQ(summary.durationSeconds, 2.0);
    EXPECT_DOUBLE_EQ(InspectModelAnimationSummary(path, "Missing").durationSeconds, 0.0);
    std::filesystem::remove(path);
}

TEST(ModelAnimationsTest, DoesNotTreatAnImpossibleFooterOrPhysicalTrailingBytesAsATakeSection) {
    const auto path = std::filesystem::temp_directory_path() / "ae_takes_footer_range_test.asset";
    ASSERT_TRUE(SaveMeshAsset(Triangle(), path));
    auto file = ReadAeFile(path);
    ASSERT_TRUE(file);
    auto& payload = file->second;
    payload.insert(payload.end(), 8U, std::byte{0xff}); // bogus u64 offset must not wrap
    const auto tag = kModelAnimationSectionTag;
    const auto* raw = reinterpret_cast<const std::byte*>(&tag);
    payload.insert(payload.end(), raw, raw + sizeof(tag));
    ASSERT_TRUE(WriteAeFile(path, AssetKind::Mesh, payload));
    // An envelope can contain trailing bytes outside its declared payload. They are not model data.
    { std::ofstream out(path, std::ios::binary | std::ios::app); out.write("UVAN", 4); }
    std::vector<std::byte> geometry;
    ASSERT_TRUE(ReadModelGeometryPayload(path, geometry));
    EXPECT_EQ(geometry, payload);
    EXPECT_TRUE(ListModelAnimations(path).empty());
    std::filesystem::remove(path);
}

TEST(ModelAnimationsTest, RejectsTakeLengthRunningIntoFooterWithoutChangingOutputClip) {
    const auto path = std::filesystem::temp_directory_path() / "ae_takes_range_error_test.asset";
    ASSERT_TRUE(SaveMeshAsset(Triangle(), path));
    ASSERT_TRUE(SaveModelAnimations(path, {Take("Walk", 1.0)}, 99));
    auto file = ReadAeFile(path);
    ASSERT_TRUE(file.has_value());
    auto& bytes = file->second;
    constexpr std::size_t footer = sizeof(std::uint64_t) + sizeof(std::uint32_t);
    ASSERT_GT(bytes.size(), footer);
    std::uint64_t start = 0;
    std::memcpy(&start, bytes.data() + bytes.size() - footer, sizeof(start));
    const std::size_t lengthAt = static_cast<std::size_t>(start) + 20U + 4U + 4U + sizeof(double);
    const auto tooLong = static_cast<std::uint32_t>(bytes.size() - footer - (lengthAt + 4U) + 1U);
    std::memcpy(bytes.data() + lengthAt, &tooLong, sizeof(tooLong));
    ASSERT_TRUE(WriteAeFile(path, AssetKind::Mesh, bytes));
    AnimationClipAsset clip = Take("Existing", 2.0);
    EXPECT_FALSE(LoadModelAnimation(path, "Walk", clip));
    EXPECT_EQ(clip.clipId, "Existing");
    EXPECT_TRUE(ListModelAnimations(path).empty());
    std::vector<AnimationClipAsset> clips;
    std::uint64_t stamp = 7;
    EXPECT_FALSE(LoadAllModelAnimations(path, clips, &stamp));
    EXPECT_EQ(stamp, 0U);
    std::filesystem::remove(path);
}

} // namespace
} // namespace AE::Asset

TEST(ModelAnimationsTest, DisplayNameReadsModelAndTake) {
    EXPECT_EQ(AE::Asset::AssetDisplayName("Imported/Hero.fbx.asset#Walk"), "Hero / Walk");
    EXPECT_EQ(AE::Asset::AssetDisplayName("Imported/Jogging.fbx.asset#Jogging"), "Jogging");
    EXPECT_EQ(AE::Asset::AssetDisplayName("Content/Run.acast"), "Run");
}
