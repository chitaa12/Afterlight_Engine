// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#include "editor_motionrig_quick_setup.h"

#include "retarget_match.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace AE::Editor {
namespace {

using Math::Vector3;

MotionRigQuickSetup Failure(const char* message) { return {{}, message}; }

void Name(MotionRigQuickSetup& plan, const char* field, const Retarget::RetargetSkeleton& rig, int index) {
    plan.values.push_back({field, Scene::AnimationExternalValueKind::Text, 0.0F, rig.bones[index].name});
}

void Axis(MotionRigQuickSetup& plan, std::string_view prefix, Vector3 axis) {
    const float values[]{axis.x, axis.y, axis.z};
    for (int i = 0; i < 3; ++i)
        plan.values.push_back({std::string(prefix) + "_" + "xyz"[i], Scene::AnimationExternalValueKind::Float, values[i], {}});
}

bool Ancestor(const Retarget::RetargetSkeleton& rig, int parent, int child) {
    for (; child >= 0; child = rig.bones[child].parent)
        if (child == parent)
            return true;
    return false;
}

struct Map final {
    Retarget::RetargetSkeleton rig;
    const Retarget::HumanoidReference& ref = Retarget::GetHumanoidReference();
    Retarget::HumanoidMatch match;

    int Match(const char* role, const char* exactAlias = nullptr) const {
        const int i = Retarget::FindBone(ref.skeleton, role);
        if (i >= 0 && static_cast<std::size_t>(i) < match.joints.size()) {
            const auto& joint = match.joints[i];
            if (joint.bone >= 0 && (joint.status == Retarget::JointStatus::Good ||
                                    joint.status == Retarget::JointStatus::Warning))
                return joint.bone;
        }
        return exactAlias ? Retarget::FindBone(rig, exactAlias) : -1;
    }
};

struct Leg final { int upper, lower, ankle, toe; };
std::array<Leg, 2> Legs(const Map& m) {
    // Some older skinned sample rigs use numbered joint names. Keep these
    // exact aliases; don't guess that every numbered child is a usable leg.
    return {{
        {m.Match("AE_Thigh_LE", "leg_joint_L_1"), m.Match("AE_Shin_LE", "leg_joint_L_2"),
         m.Match("AE_Foot_LE", "leg_joint_L_3"), m.Match("AE_Toe_LE", "leg_joint_L_5")},
        {m.Match("AE_Thigh_RE", "leg_joint_R_1"), m.Match("AE_Shin_RE", "leg_joint_R_2"),
         m.Match("AE_Foot_RE", "leg_joint_R_3"), m.Match("AE_Toe_RE", "leg_joint_R_5")}
    }};
}

struct Basis final { Vector3 up; Vector3 forward; };
std::optional<Basis> StanceBasis(const Map& m, const std::array<Leg, 2>& legs, int head, int pelvis) {
    for (const auto& l : legs)
        if (l.ankle < 0 || l.toe < 0 || l.toe == l.ankle || !Ancestor(m.rig, l.ankle, l.toe))
            return std::nullopt;
    if (head < 0 || pelvis < 0 || head == pelvis || !Ancestor(m.rig, pelvis, head))
        return std::nullopt;
    const auto world = Retarget::ComputeWorldTransforms(m.rig);
    const auto at = [&](int i) { return world[i].position; };
    const auto torso = at(head) - at(pelvis);
    const auto across = at(legs[0].ankle) - at(legs[1].ankle);
    if (Math::Length(torso) < 0.10F || Math::Length(across) < 0.025F)
        return std::nullopt;
    const auto side = Math::Normalize(across);
    const auto sagittal = [&](Vector3 v) { return v - side * Math::Dot(v, side); };
    const auto l = sagittal(at(legs[0].toe) - at(legs[0].ankle));
    const auto r = sagittal(at(legs[1].toe) - at(legs[1].ankle));
    if (Math::Length(l) < 0.025F || Math::Length(r) < 0.025F ||
        Math::Dot(Math::Normalize(l), Math::Normalize(r)) < 0.65F)
        return std::nullopt;
    // Toes may dip below the ankles. Remove that pitch while retaining the
    // sign given by both toe chains and the upright defined by the torso.
    auto up = Math::Normalize(sagittal(torso));
    constexpr Vector3 axes[]{{1.0F, 0.0F, 0.0F}, {0.0F, 1.0F, 0.0F}, {0.0F, 0.0F, 1.0F}};
    for (const auto axis : axes) {
        const float d = Math::Dot(up, axis);
        if (std::abs(d) > 0.99F) {
            up = axis * std::copysign(1.0F, d);
            break;
        }
    }
    const auto plane = [&](Vector3 v) { return v - up * Math::Dot(v, up); };
    const auto leftFlat = plane(l);
    const auto rightFlat = plane(r);
    if (Math::Length(leftFlat) < 0.02F || Math::Length(rightFlat) < 0.02F ||
        Math::Dot(Math::Normalize(leftFlat), Math::Normalize(rightFlat)) < 0.70F)
        return std::nullopt;
    return Basis{up, Math::Normalize(leftFlat + rightFlat)};
}

int Wrist(const Map& m, int forearm, int hand, bool right) {
    const auto& bones = m.rig.bones;
    if (bones[hand].parent == forearm)
        return hand;
    // Bind the one identifiable articulated wrist on a forearm-to-hand
    // path, never collapse a twist or skip a joint on that chain.
    const int parent = bones[hand].parent;
    if (parent < 0 || bones[parent].parent != forearm)
        return -1;
    for (const char* alias : right ? std::array{"wrist.r", "wrist_r", "rightwrist"}
                                  : std::array{"wrist.l", "wrist_l", "leftwrist"})
        if (bones[parent].name == alias)
            return parent;
    return -1;
}

} // namespace

MotionRigQuickSetup PlanMotionRigQuickSetup(const Scene::Skeleton3DComponent& source,
                                            std::string_view nodeType, bool rightArm) {
    Map m;
    m.rig.bones.reserve(source.bones.size());
    if (source.bones.empty() || source.bones.size() > Scene::kMaximumSkeletonBones)
        return Failure("Select a valid humanoid skeleton first.");
    for (const auto& b : source.bones) {
        if (!Math::IsFinite(b.localScale))
            return Failure("The skeleton has invalid rest scales.");
        const auto [small, large] = std::minmax({b.localScale.x, b.localScale.y, b.localScale.z});
        if (small <= 0.0F || large - small > 1.0e-5F * large)
            return Failure("MotionRig needs positive uniform bone scale.");
        m.rig.bones.push_back({b.name, b.parentIndex, b.localPosition, b.localRotation, b.localScale.x});
    }
    if (!Retarget::IsRetargetSkeletonValid(m.rig))
        return Failure("Select a valid humanoid skeleton first.");
    m.match = Retarget::MatchHumanoid(m.rig, m.ref);
    const int head = m.Match("AE_Head_CE", "Skeleton_neck_joint_2");
    const int pelvis = m.Match("AE_Hips_CE", "Skeleton_torso_joint_1");
    const auto legs = Legs(m);
    const auto basis = StanceBasis(m, legs, head, pelvis);

    MotionRigQuickSetup plan;
    if (nodeType == "motionrig.planted_turn") {
        for (const auto& l : legs)
            if (pelvis < 0 || l.upper < 0 || l.lower < 0 || l.ankle < 0 || l.upper == pelvis ||
                !Ancestor(m.rig, pelvis, l.upper) || m.rig.bones[l.lower].parent != l.upper ||
                m.rig.bones[l.ankle].parent != l.lower)
                return Failure("Can't identify both direct leg chains. No settings changed.");
        if (Ancestor(m.rig, legs[0].upper, legs[1].upper) || Ancestor(m.rig, legs[1].upper, legs[0].upper))
            return Failure("The two legs do not form separate chains. No settings changed.");
        if (!basis || Ancestor(m.rig, legs[0].upper, head) || Ancestor(m.rig, legs[1].upper, head))
            return Failure("Can't infer the stance axes from both toes and torso. No settings changed.");
        Name(plan, "pelvis", m.rig, pelvis);
        for (int i = 0; i < 2; ++i) {
            Name(plan, i == 0 ? "thigh_l" : "thigh_r", m.rig, legs[i].upper);
            Name(plan, i == 0 ? "shin_l" : "shin_r", m.rig, legs[i].lower);
            Name(plan, i == 0 ? "foot_l" : "foot_r", m.rig, legs[i].ankle);
        }
        Name(plan, "stabilize", m.rig, head);
        Axis(plan, "up", basis->up);
        const auto world = Retarget::ComputeWorldTransforms(m.rig);
        Axis(plan, "forward", Math::RotateVector(Math::Conjugate(world[pelvis].rotation), basis->forward));
        plan.message = "Mapped legs, pelvis and stance axes. Check your Look At target.";
        return plan;
    }
    if (nodeType != "motionrig.hand_anchor" && nodeType != "motionrig.two_bone_arm_ik")
        return Failure("Quick Setup is not available for this node.");
    const int upper = rightArm ? m.Match("AE_UpperArm_RE", "Skeleton_arm_joint_R")
                               : m.Match("AE_UpperArm_LE", "Skeleton_arm_joint_L__4_");
    const int lower = rightArm ? m.Match("AE_ForeArm_RE", "Skeleton_arm_joint_R__2_")
                               : m.Match("AE_ForeArm_LE", "Skeleton_arm_joint_L__3_");
    const int hand = rightArm ? m.Match("AE_Hand_RE", "Skeleton_arm_joint_R__3_")
                              : m.Match("AE_Hand_LE", "Skeleton_arm_joint_L__2_");
    if (upper < 0 || lower < 0 || hand < 0 || m.rig.bones[lower].parent != upper)
        return Failure("Can't identify a direct upper-arm and forearm chain. No settings changed.");
    const int tip = Wrist(m, lower, hand, rightArm);
    if (tip < 0)
        return Failure("Can't identify a direct wrist under the forearm. No settings changed.");
    if (nodeType == "motionrig.hand_anchor" && (head < 0 || Ancestor(m.rig, upper, head)))
        return Failure("Can't identify a separate head anchor. No settings changed.");
    Name(plan, "upper", m.rig, upper);
    Name(plan, "lower", m.rig, lower);
    Name(plan, "hand", m.rig, tip);
    if (head >= 0)
        Name(plan, "measure_head", m.rig, head);
    if (nodeType == "motionrig.hand_anchor") {
        Name(plan, "anchor", m.rig, head);
        if (basis) {
            const auto world = Retarget::ComputeWorldTransforms(m.rig);
            Axis(plan, "aim", Math::RotateVector(Math::Conjugate(world[head].rotation), basis->forward));
        }
    }
    plan.message = basis || nodeType == "motionrig.two_bone_arm_ik" ? "Mapped the arm. Check the preview."
        : "Mapped the arm; head forward was left unchanged. Check that axis manually.";
    return plan;
}

} // namespace AE::Editor
