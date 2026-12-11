// Copyright (c) 2026 Westward Studio. All Rights Reserved.

// Not a check: a way to make content to look at. With AE_POSEDRIVE_DEMO_DIR set to a folder, it writes a small project
// there (walk and run cycles of a humanoid skeleton, an Animation Library holding them, and the asset registry that
// knows them) so the editor can be opened on it. Without the variable the test is skipped.

#include "animation_clip_asset.h"
#include "animation_library_asset.h"
#include "asset_database.h"
#include "pose_database_asset.h"
#include "posedrive_api.h"
#include "quaternion.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <numbers>
#include <string>
#include <vector>

namespace AE::PoseDrive {
namespace {

using Asset::AnimationAssetBoneTrack;
using Asset::AnimationAssetPose;
using Asset::AnimationAssetRestBone;
using Asset::AnimationClipAsset;

::AE::Math::Quaternion About(const float x, const float y, const float z) {
    ::AE::Math::Quaternion q;
    (void)::AE::Math::TryMakeEuler(::AE::Math::Vector3{x, y, z}, q);
    return q;
}

/// A humanoid walking in place of its own accord: the hips travel at `speed` metres per second, the legs and arms swing.
AnimationClipAsset MakeCycle(const std::string& id, const float speed, const float swing, const double duration) {
    AnimationClipAsset clip;
    clip.clipId = id;
    clip.durationSeconds = duration;
    clip.conformed = true;
    const ::AE::Math::Vector3 one{1.0F, 1.0F, 1.0F};
    clip.rest = {
        AnimationAssetRestBone{"Hips", -1, {0.0F, 1.0F, 0.0F}, {}, one},
        AnimationAssetRestBone{"Spine", 0, {0.0F, 0.30F, 0.0F}, {}, one},
        AnimationAssetRestBone{"Head", 1, {0.0F, 0.45F, 0.0F}, {}, one},
        AnimationAssetRestBone{"LeftArm", 1, {0.20F, 0.35F, 0.0F}, {}, one},
        AnimationAssetRestBone{"LeftHand", 3, {0.0F, -0.55F, 0.0F}, {}, one},
        AnimationAssetRestBone{"RightArm", 1, {-0.20F, 0.35F, 0.0F}, {}, one},
        AnimationAssetRestBone{"RightHand", 5, {0.0F, -0.55F, 0.0F}, {}, one},
        AnimationAssetRestBone{"LeftUpLeg", 0, {0.10F, 0.0F, 0.0F}, {}, one},
        AnimationAssetRestBone{"LeftLeg", 7, {0.0F, -0.45F, 0.0F}, {}, one},
        AnimationAssetRestBone{"LeftFoot", 8, {0.0F, -0.45F, 0.0F}, {}, one},
        AnimationAssetRestBone{"RightUpLeg", 0, {-0.10F, 0.0F, 0.0F}, {}, one},
        AnimationAssetRestBone{"RightLeg", 10, {0.0F, -0.45F, 0.0F}, {}, one},
        AnimationAssetRestBone{"RightFoot", 11, {0.0F, -0.45F, 0.0F}, {}, one},
    };
    std::vector<AnimationAssetBoneTrack> tracks(clip.rest.size());
    for (std::size_t i = 0U; i < tracks.size(); ++i) {
        tracks[i].bone = clip.rest[i].bone;
    }
    const int frames = std::max(2, static_cast<int>(std::lround(duration * 30.0)));
    const float tau = 2.0F * std::numbers::pi_v<float>;
    for (int frame = 0; frame <= frames; ++frame) {
        const double t = frame == frames ? duration : duration * static_cast<double>(frame) / static_cast<double>(frames);
        const float phase = tau * static_cast<float>(t / duration);
        const auto key = [&](const std::size_t bone, const ::AE::Math::Vector3& position, const ::AE::Math::Quaternion& rotation) {
            tracks[bone].samples.push_back({t, AnimationAssetPose{position, rotation, {1.0F, 1.0F, 1.0F}}});
        };
        key(0, {0.0F, 1.0F + 0.02F * std::sin(2.0F * phase), speed * static_cast<float>(t)}, About(0.0F, 0.0F, 0.0F));
        key(7, clip.rest[7].position, About(swing * std::sin(phase), 0.0F, 0.0F));
        key(8, clip.rest[8].position, About(swing * 0.8F * std::max(0.0F, -std::sin(phase + 0.6F)), 0.0F, 0.0F));
        key(10, clip.rest[10].position, About(-swing * std::sin(phase), 0.0F, 0.0F));
        key(11, clip.rest[11].position, About(swing * 0.8F * std::max(0.0F, std::sin(phase + 0.6F)), 0.0F, 0.0F));
        key(3, clip.rest[3].position, About(-swing * 0.8F * std::sin(phase), 0.0F, 0.0F));
        key(5, clip.rest[5].position, About(swing * 0.8F * std::sin(phase), 0.0F, 0.0F));
    }
    for (AnimationAssetBoneTrack& track : tracks) {
        if (!track.samples.empty()) {
            clip.bones.push_back(std::move(track));
        }
    }
    return clip;
}

TEST(PoseDriveDemoContent, WritesAProjectToLookAt) {
    const char* dir = std::getenv("AE_POSEDRIVE_DEMO_DIR");
    if (dir == nullptr || *dir == '\0') {
        GTEST_SKIP() << "AE_POSEDRIVE_DEMO_DIR is not set";
    }
    const std::filesystem::path root = dir;
    const std::filesystem::path previous = std::filesystem::current_path();
    std::filesystem::create_directories(root / "assets" / "Animations");
    std::filesystem::current_path(root);

    Asset::AssetDatabase database;
    struct Spec { const char* name; float speed; float swing; double duration; };
    const Spec specs[] = {{"Walk_Fwd", 1.4F, 0.45F, 1.0}, {"Walk_Slow", 0.8F, 0.30F, 1.4},
                          {"Jog_Fwd", 3.0F, 0.70F, 0.7}, {"Run_Fwd", 4.8F, 0.95F, 0.55}};
    Asset::AnimationLibraryAsset library;
    library.libraryId = "Locomotion";
    for (const Spec& spec : specs) {
        const std::filesystem::path file = std::filesystem::path("assets") / "Animations" / (std::string(spec.name) + ".acast");
        ASSERT_TRUE(Asset::SaveAnimationClipAsset(MakeCycle(spec.name, spec.speed, spec.swing, spec.duration), file));
        const Asset::AssetGuid guid = database.Register(file);
        ASSERT_FALSE(guid == Asset::AssetGuid{});
        library.entries.push_back(Asset::AnimationLibraryEntry{guid, spec.name});
    }
    const std::filesystem::path libraryFile = std::filesystem::path("assets") / "Animations" / "Locomotion.acast";
    ASSERT_TRUE(Asset::SaveAnimationLibraryAsset(library, libraryFile));
    (void)database.Register(libraryFile);
    const std::filesystem::path databaseFile = std::filesystem::path("assets") / "Locomotion.asset";
    Asset::PoseDatabaseAsset starter;
    starter.databaseId = "Locomotion";
    starter.schemaJson = SerializePoseSchema(Api::MakeStarterSchema());
    ASSERT_TRUE(Asset::SavePoseDatabaseAsset(starter, databaseFile));
    (void)database.Register(databaseFile);
    ASSERT_TRUE(database.Save(".aeassetdb"));
    std::filesystem::current_path(previous);
}

} // namespace
} // namespace AE::PoseDrive
