// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "retarget_playback.h"

#include <algorithm>
#include <array>
#include <string>
#include <unordered_set>
#include <vector>

#include "retarget_humanoid.h"
#include "retarget_names.h"

namespace AE::Retarget {
namespace {

[[nodiscard]] const std::unordered_set<std::string>& DrivingBones() {
    static const std::unordered_set<std::string> bones = [] {
        std::unordered_set<std::string> names;
        const HumanoidReference& reference = GetHumanoidReference();
        for (std::size_t index = 0U; index < reference.skeleton.bones.size(); ++index) {
            const HumanoidBoneKind kind = reference.info[index].kind;
            if (kind == HumanoidBoneKind::Root || kind == HumanoidBoneKind::IK ||
                reference.info[index].key == "C|hips") {
                names.insert(reference.skeleton.bones[index].name);
            }
        }
        return names;
    }();
    return bones;
}

struct World final {
    Math::Vector3 position{};
    Math::Quaternion rotation{};
};

/// A bone's world position, walking down from its root; false when the parents do not lead to it.
[[nodiscard]] bool WorldOf(std::span<const RestBoneView> skeleton, const std::size_t bone, Math::Vector3& out) {
    std::vector<std::size_t> chain;
    for (std::int32_t at = static_cast<std::int32_t>(bone); at >= 0;) {
        if (static_cast<std::size_t>(at) >= skeleton.size() || chain.size() > skeleton.size()) {
            return false; // out-of-range parent or a loop
        }
        chain.push_back(static_cast<std::size_t>(at));
        at = skeleton[static_cast<std::size_t>(at)].parent;
    }
    World world;
    world.rotation = Math::Quaternion{};
    for (auto link = chain.rbegin(); link != chain.rend(); ++link) {
        const RestBoneView& part = skeleton[*link];
        world.position = world.position + Math::RotateVector(world.rotation, part.position);
        world.rotation = Math::Multiply(world.rotation, part.rotation);
    }
    out = world.position;
    return true;
}

struct HumanoidLabel final {
    std::string_view canonical;
    std::string legacy;
};

[[nodiscard]] const std::array<HumanoidLabel, 5>& GroundingLabels() {
    static const auto labels = [] {
        const HumanoidReference& reference = GetHumanoidReference();
        constexpr std::array<std::string_view, 5> keys{"C|hips", "L|foot", "R|foot", "L|toe", "R|toe"};
        std::array<HumanoidLabel, keys.size()> result{};
        for (std::size_t role = 0U; role < keys.size(); ++role) {
            const auto bone = std::ranges::find(reference.info, keys[role], &HumanoidBoneInfo::key);
            if (bone != reference.info.end()) {
                const auto index = static_cast<std::size_t>(bone - reference.info.begin());
                result[role].canonical = reference.skeleton.bones[index].name;
            }
            result[role].legacy = MakeHumanoidBoneName(keys[role]);
        }
        return result;
    }();
    return labels;
}

[[nodiscard]] std::size_t IndexOf(const std::span<const RestBoneView> skeleton, const HumanoidLabel& label) {
    const auto canonical = label.canonical.empty() ? skeleton.end() :
        std::ranges::find(skeleton, label.canonical, &RestBoneView::name);
    auto found = canonical;
    if (found == skeleton.end()) {
        found = std::ranges::find(skeleton, label.legacy, &RestBoneView::name);
    }
    return found == skeleton.end() ? skeleton.size() : static_cast<std::size_t>(found - skeleton.begin());
}

} // namespace

float ConformedHipsHeight(const std::span<const RestBoneView> skeleton) {
    Math::Vector3 hips{};
    // Current conformed assets use AE labels; existing saved clips can still carry legacy labels.
    // Prefer the canonical label and avoid allocating normalized names on the playback path.
    const auto& labels = GroundingLabels();
    const std::size_t hipsIndex = IndexOf(skeleton, labels.front());
    if (hipsIndex >= skeleton.size() || !WorldOf(skeleton, hipsIndex, hips)) {
        return 0.0F;
    }
    bool found = false;
    float ground = 0.0F;
    for (std::size_t role = 1U; role < labels.size(); ++role) {
        const std::size_t index = IndexOf(skeleton, labels[role]);
        Math::Vector3 position{};
        if (index < skeleton.size() && WorldOf(skeleton, index, position)) {
            ground = found ? std::min(ground, position.y) : position.y;
            found = true;
        }
    }
    return std::max(hips.y - (found ? ground : 0.0F), 0.0F);
}

bool ConformedPlayback::DrivesTranslation(const std::string_view boneName) {
    if (DrivingBones().contains(std::string{boneName})) {
        return true;
    }
    // Older conformed clips and callers may still use the pre-AE humanoid labels.
    const std::string key = MakeBoneKey(boneName);
    const std::string words = key.size() > 2U ? key.substr(2U) : std::string{};
    return key == "C|root" || key == "C|hips" || words.starts_with("ik ");
}

Math::Vector3 ConformedPlayback::Position(const std::string_view boneName, const Math::Vector3& sampled,
                                                   const Math::Vector3& rest) const {
    if (!active) {
        return sampled;
    }
    return DrivesTranslation(boneName) ? sampled * heightScale : rest;
}

ConformedPlayback PlanConformedPlayback(const Asset::AnimationClipAsset& clip,
                                              const std::span<const RestBoneView> skeleton) {
    ConformedPlayback plan;
    if (!clip.conformed) {
        return plan;
    }
    plan.active = true;
    std::vector<RestBoneView> clipRest;
    clipRest.reserve(clip.rest.size());
    for (const Asset::AnimationAssetRestBone& bone : clip.rest) {
        clipRest.push_back(RestBoneView{bone.bone, bone.parent, bone.position, bone.rotation});
    }
    const float clipHeight = ConformedHipsHeight(clipRest);
    const float characterHeight = ConformedHipsHeight(skeleton);
    if (clipHeight > 1e-4F && characterHeight > 1e-4F) {
        plan.heightScale = characterHeight / clipHeight;
    }
    return plan;
}

} // namespace AE::Retarget
