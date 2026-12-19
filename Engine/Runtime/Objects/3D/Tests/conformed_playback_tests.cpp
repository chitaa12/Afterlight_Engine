// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include <cmath>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "animation_clip_asset.h"
#include "animation_sequencer_component.h"
#include "animation_sequencer.h"
#include "skeleton_3d.h"
#include "retarget_humanoid.h"
#include "retarget_playback.h"

namespace AE::Scene {
namespace {

using Math::Vector3;

/// A character conformed to the humanoid, `scale` times as big in every bone length.
[[nodiscard]] Skeleton3DComponent MakeCharacter(const float scale) {
    const Retarget::HumanoidReference& reference = Retarget::GetHumanoidReference();
    Skeleton3DComponent skeleton;
    for (const Retarget::RetargetBone& bone : reference.skeleton.bones) {
        SkeletonBone out;
        out.name = bone.name;
        out.parentIndex = bone.parent;
        out.localPosition = bone.position * scale;
        out.localRotation = bone.rotation;
        skeleton.bones.push_back(std::move(out));
    }
    return skeleton;
}

/// A conformed clip made on the reference-sized rig: the hips travel forward, an upper arm turns,
/// and every track carries the rig's own translation (which is what must not stretch a bigger
/// or smaller character).
[[nodiscard]] Asset::AnimationClipAsset MakeConformedClip(const bool conformed) {
    const Retarget::HumanoidReference& reference = Retarget::GetHumanoidReference();
    Asset::AnimationClipAsset clip;
    clip.clipId = "walk";
    clip.durationSeconds = 1.0;
    clip.conformed = conformed;
    for (const Retarget::RetargetBone& bone : reference.skeleton.bones) {
        clip.rest.push_back(Asset::AnimationAssetRestBone{bone.name, bone.parent, bone.position, bone.rotation,
                                                             Vector3{1.0F, 1.0F, 1.0F}});
    }
    for (const char* name : {"AE_Hips_CE", "AE_UpperArm_LE", "AE_ForeArm_LE", "AEI_IKFoot_LE", "AE_Root_CE"}) {
        const std::int32_t index = Retarget::FindBone(reference.skeleton, name);
        const Retarget::RetargetBone& bone = reference.skeleton.bones[static_cast<std::size_t>(index)];
        Asset::AnimationAssetBoneTrack track;
        track.bone = name;
        for (int frame = 0; frame < 2; ++frame) {
            Asset::AnimationAssetSample sample;
            sample.timeSeconds = static_cast<double>(frame);
            sample.pose.position = bone.position;
            sample.pose.rotation = bone.rotation;
            if (std::string{name} == "AE_Hips_CE") {
                sample.pose.position = sample.pose.position + Vector3{0.0F, 0.0F, 0.5F * static_cast<float>(frame)};
            }
            if (std::string{name} == "AE_UpperArm_LE") {
                Math::Quaternion turn{};
                EXPECT_TRUE(Math::TryMakeAxisAngle({0.0F, 0.0F, 1.0F}, 0.5F * static_cast<float>(frame), turn));
                sample.pose.rotation = Math::Multiply(bone.rotation, turn);
            }
            track.samples.push_back(sample);
        }
        clip.bones.push_back(std::move(track));
    }
    return clip;
}

[[nodiscard]] const SkeletonBonePose& PoseOf(const Skeleton3DComponent& skeleton, const char* name) {
    for (std::size_t index = 0U; index < skeleton.bones.size(); ++index) {
        if (skeleton.bones[index].name == name) {
            return skeleton.pose[index];
        }
    }
    ADD_FAILURE() << name;
    return skeleton.pose.front();
}

[[nodiscard]] Skeleton3DComponent Play(Skeleton3DComponent skeleton, const Asset::AnimationClipAsset& clip) {
    AnimationSequencerComponent player;
    player.loopMode = AnimationLoopMode::Once;
    player.isPlaying = true;
    EXPECT_TRUE(StepSkeletalAnimationSequencer(player, clip, 1.0F, skeleton));
    return skeleton;
}

TEST(ConformedPlaybackTest, ABiggerCharacterKeepsItsOwnLimbsAndScalesOnlyWhatPlacesTheBody) {
    const Asset::AnimationClipAsset clip = MakeConformedClip(true);
    const Skeleton3DComponent character = MakeCharacter(1.2F);
    const Skeleton3DComponent played = Play(character, clip);
    const Retarget::HumanoidReference& reference = Retarget::GetHumanoidReference();
    const auto restOf = [&](const char* name) {
        return reference.skeleton.bones[static_cast<std::size_t>(Retarget::FindBone(reference.skeleton, name))].position;
    };

    // The hips travelled 0.5 forward in the clip; on a 1.2 times taller character, 0.6.
    const SkeletonBonePose& hips = PoseOf(played, "AE_Hips_CE");
    EXPECT_NEAR(hips.position.z, (restOf("AE_Hips_CE").z + 0.5F) * 1.2F, 1e-3F);
    EXPECT_NEAR(hips.position.y, restOf("AE_Hips_CE").y * 1.2F, 1e-3F);
    // The IK target follows the body's scale.
    EXPECT_NEAR(PoseOf(played, "AEI_IKFoot_LE").position.x, restOf("AEI_IKFoot_LE").x * 1.2F, 1e-3F);
    // A limb keeps the character's own length: the clip's translation for it is ignored.
    const Vector3 ownForeArm = restOf("AE_ForeArm_LE") * 1.2F;
    const Vector3 foreArm = PoseOf(played, "AE_ForeArm_LE").position;
    EXPECT_NEAR(foreArm.x, ownForeArm.x, 1e-5F);
    EXPECT_NEAR(foreArm.y, ownForeArm.y, 1e-5F);
    EXPECT_NEAR(foreArm.z, ownForeArm.z, 1e-5F);
    // Rotation still comes from the clip.
    const Math::Quaternion& turned = PoseOf(played, "AE_UpperArm_LE").rotation;
    const Math::Quaternion& rest = reference.skeleton.bones[static_cast<std::size_t>(Retarget::FindBone(reference.skeleton, "AE_UpperArm_LE"))].rotation;
    EXPECT_GT(std::abs(turned.x - rest.x) + std::abs(turned.y - rest.y) + std::abs(turned.z - rest.z) + std::abs(turned.w - rest.w), 0.1F);
}

TEST(ConformedPlaybackTest, ACharacterTheSizeOfTheClipsRigIsPlayedAsAuthored) {
    const Asset::AnimationClipAsset clip = MakeConformedClip(true);
    const Skeleton3DComponent played = Play(MakeCharacter(1.0F), clip);
    const Retarget::HumanoidReference& reference = Retarget::GetHumanoidReference();
    const Vector3 hipsRest = reference.skeleton.bones[static_cast<std::size_t>(Retarget::FindBone(reference.skeleton, "AE_Hips_CE"))].position;
    EXPECT_NEAR(PoseOf(played, "AE_Hips_CE").position.z, hipsRest.z + 0.5F, 1e-3F);
}

TEST(ConformedPlaybackTest, AClipThatIsNotConformedIsPlayedExactlyAsBefore) {
    const Asset::AnimationClipAsset clip = MakeConformedClip(false);
    const Skeleton3DComponent played = Play(MakeCharacter(1.2F), clip);
    const Retarget::HumanoidReference& reference = Retarget::GetHumanoidReference();
    const Vector3 foreArmRest = reference.skeleton.bones[static_cast<std::size_t>(Retarget::FindBone(reference.skeleton, "AE_ForeArm_LE"))].position;
    // The clip's own translation, unscaled, as it always was.
    EXPECT_NEAR(PoseOf(played, "AE_ForeArm_LE").position.x, foreArmRest.x, 1e-5F);
    EXPECT_NEAR(PoseOf(played, "AE_Hips_CE").position.z, reference.skeleton.bones[static_cast<std::size_t>(Retarget::FindBone(reference.skeleton, "AE_Hips_CE"))].position.z + 0.5F, 1e-3F);
}

TEST(ConformedPlaybackTest, ScrubbingUsesTheSameRuleAsPlaying) {
    const Asset::AnimationClipAsset clip = MakeConformedClip(true);
    Skeleton3DComponent scrubbed = MakeCharacter(1.2F);
    ASSERT_TRUE(PoseSkeletonAtTime(clip, 1.0, scrubbed));
    const Skeleton3DComponent played = Play(MakeCharacter(1.2F), clip);
    for (const char* name : {"AE_Hips_CE", "AE_ForeArm_LE", "AEI_IKFoot_LE", "AE_UpperArm_LE"}) {
        const Vector3 a = PoseOf(scrubbed, name).position;
        const Vector3 b = PoseOf(played, name).position;
        EXPECT_NEAR(a.x, b.x, 1e-4F) << name;
        EXPECT_NEAR(a.y, b.y, 1e-4F) << name;
        EXPECT_NEAR(a.z, b.z, 1e-4F) << name;
    }
}

TEST(ConformedPlaybackTest, HipsHeightIsMeasuredAboveTheLowestFoot) {
    const Skeleton3DComponent character = MakeCharacter(1.0F);
    std::vector<Retarget::RestBoneView> view;
    for (const SkeletonBone& bone : character.bones) {
        view.push_back(Retarget::RestBoneView{bone.name, bone.parentIndex, bone.localPosition, bone.localRotation});
    }
    EXPECT_NEAR(Retarget::ConformedHipsHeight(view), Retarget::GetHumanoidReference().hipsHeight, 1e-3F);
    EXPECT_FLOAT_EQ(Retarget::ConformedHipsHeight({}), 0.0F);
    EXPECT_TRUE(Retarget::ConformedPlayback::DrivesTranslation("AE_Hips_CE"));
    EXPECT_TRUE(Retarget::ConformedPlayback::DrivesTranslation("IKHand_R"));
    EXPECT_TRUE(Retarget::ConformedPlayback::DrivesTranslation("AE_Root_CE"));
    EXPECT_FALSE(Retarget::ConformedPlayback::DrivesTranslation("AE_ForeArm_LE"));
    EXPECT_FALSE(Retarget::ConformedPlayback::DrivesTranslation("Prop_R"));
}

TEST(ConformedPlaybackTest, HipsHeightAcceptsLegacyAndCanonicalRestNames) {
    std::vector<Retarget::RestBoneView> rest{
        {"Root", -1, {0.0F, 5.0F, 0.0F}, {}},
        {"Hips", 0, {0.0F, 1.2F, 0.0F}, {}},
        {"Foot_L", 1, {0.0F, -0.8F, 0.0F}, {}},
        {"Foot_R", 1, {0.0F, -0.7F, 0.0F}, {}},
        {"Toe_L", 2, {0.0F, -0.26F, 0.0F}, {}},
        {"Toe_R", 3, {0.0F, -0.28F, 0.0F}, {}},
    };
    constexpr float kHipsToLowestToe = 1.06F;
    EXPECT_NEAR(Retarget::ConformedHipsHeight(rest), kHipsToLowestToe, 1e-5F);

    // Canonical hips and the lowest toe can coexist with legs using the old names.
    rest[1].name = "AE_Hips_CE";
    rest[4].name = "AE_Toe_LE";
    EXPECT_NEAR(Retarget::ConformedHipsHeight(rest), kHipsToLowestToe, 1e-5F);

    // Without either toe, the lowest foot still determines the height above ground.
    rest.resize(4U);
    EXPECT_NEAR(Retarget::ConformedHipsHeight(rest), 0.8F, 1e-5F);
}

} // namespace
} // namespace AE::Scene
