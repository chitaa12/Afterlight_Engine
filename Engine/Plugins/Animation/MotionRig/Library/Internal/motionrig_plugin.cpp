// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#include "ae_plugin.hpp"
#include "motionrig.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <cmath>
#include <memory>
#include <new>

namespace {
using namespace AE::MotionRig;
uint32_t Copy(const char *text, char *out, uint32_t capacity) {
    const auto length = static_cast<uint32_t>(std::strlen(text));
    if (out && capacity) {
        const auto n = std::min(length, capacity - 1);
        std::memcpy(out, text, n);
        out[n] = 0;
    }
    return length + 1;
}
float Number(const AeGraphNodeView *node, const char *key, float fallback) {
    double value = fallback;
    if (ae::Plugin::Graph()->settingNumber(node, key, &value) != AE_OK)
        return fallback;
    return static_cast<float>(value);
}
std::string Text(const AeGraphNodeView *node, const char *key, const char *fallback) {
    char value[256]{};
    const uint32_t needed = ae::Plugin::Graph()->settingText(node, key, value, sizeof(value));
    return needed == 0 ? fallback : needed > sizeof(value) ? "" : value;
}
ArmSettings Settings(void *mode, const AeGraphNodeView *node) {
    ArmSettings s;
    s.anchored = mode != nullptr;
    s.upper = Text(node, "upper", "upperarm_l");
    s.lower = Text(node, "lower", "lowerarm_l");
    s.hand = Text(node, "hand", "hand_l");
    s.anchor = Text(node, "anchor", "head");
    s.headAim = s.anchored && Number(node, "head_aim", 0) >= 0.5F;
    s.aimAxis[0] = Number(node, "aim_x", 0);
    s.aimAxis[1] = Number(node, "aim_y", 0);
    s.aimAxis[2] = Number(node, "aim_z", 1);
    s.aimDistance = Number(node, "aim_distance", 0.4F);
    s.target[0] = Number(node, "target_x", 0.25F);
    s.target[1] = Number(node, "target_y", -0.25F);
    s.target[2] = Number(node, "target_z", 0.35F);
    s.pole[0] = Number(node, "pole_x", 0);
    s.pole[1] = Number(node, "pole_y", -1);
    s.pole[2] = Number(node, "pole_z", 0);
    s.poleAnchored = Number(node, "pole_anchor", 0) >= 0.5F;
    s.weight = Number(node, "weight", 1);
    s.minimumBendDegrees = Number(node, "min_bend", 1);
    s.maximumBendDegrees = Number(node, "max_bend", 155);
    s.orientHand = Number(node, "orient_hand", 1) >= 0.5F;
    s.orientation[0] = Number(node, "rotation_x", 0);
    s.orientation[1] = Number(node, "rotation_y", 0);
    s.orientation[2] = Number(node, "rotation_z", 0);
    s.orientation[3] = Number(node, "rotation_w", 1);
    return s;
}
struct Instance {
    ArmSettings settings;
    std::string targetParameter, weightParameter;
    std::atomic<SolveStatus> status{SolveStatus::Disabled};
    Instance(void *mode, const AeGraphNodeView *node)
        : settings(Settings(mode, node)), targetParameter(Text(node, "target_parameter", "")),
          weightParameter(Text(node, "weight_parameter", "")) {}
    Instance(const Instance &from)
        : settings(from.settings), targetParameter(from.targetParameter), weightParameter(from.weightParameter),
          status(from.status.load()) {}
};
uint32_t Validate(void *mode, const AeGraphNodeView *node, char *out, uint32_t capacity) {
    try {
        const auto s = Settings(mode, node);
        if (s.upper.empty() || s.lower.empty() || s.hand.empty() || (s.anchored && s.anchor.empty()) ||
            s.upper == s.lower || s.upper == s.hand || s.lower == s.hand)
            return Copy("Choose three distinct arm bones and an anchor outside the arm chain.", out, capacity);
        if (s.headAim && !Text(node, "target_parameter", "").empty())
            return Copy("Head Aim and Target parameter cannot be used together.", out, capacity);
        if (s.headAim && (!std::isfinite(s.aimDistance) || s.aimDistance < 0 ||
                          !std::isfinite(std::hypot(s.aimAxis[0], s.aimAxis[1], s.aimAxis[2])) ||
                          std::hypot(s.aimAxis[0], s.aimAxis[1], s.aimAxis[2]) <= 1.0e-6F))
            return Copy("Head Aim needs a nonzero local forward axis and a nonnegative distance.", out, capacity);
        AeGraphPose empty{sizeof(AeGraphPose), 0, nullptr, nullptr};
        if (ApplyArm(empty, s) == SolveStatus::InvalidSettings || s.weight < 0 || s.weight > 1)
            return Copy("Check finite transforms, weight (0..1) and elbow limits (0..179.9 degrees).", out, capacity);
        return 0;
    } catch (...) {
        return Copy("MotionRig settings could not be read.", out, capacity);
    }
}
void *Create(void *mode, const AeGraphNodeView *node) {
    try {
        if (Validate(mode, node, nullptr, 0))
            return nullptr;
        return new Instance(mode, node);
    } catch (...) {
        return nullptr;
    }
}
void *Clone(void *, void *raw) {
    try {
        return new Instance(*static_cast<Instance *>(raw));
    } catch (...) {
        return nullptr;
    }
}
void Destroy(void *, void *raw) { delete static_cast<Instance *>(raw); }
int32_t Step(void *, void *, const AeGraphStepContext *, const AeGraphStep *, AeGraphPlayback *) { return 0; }
AeResult Modify(void *, void *raw, const AeGraphStepContext *context, float, AeGraphPose *pose) {
    auto &instance = *static_cast<Instance *>(raw);
    // No settings copy here: strings would allocate on the animation worker. Overrides are restored after solving.
    auto &settings = instance.settings;
    const float savedTarget[]{settings.target[0], settings.target[1], settings.target[2]};
    const float savedWeight = settings.weight;
    bool valid = true;
    if (!instance.targetParameter.empty())
        valid =
            ae::Plugin::Graph()->parameterVector(context, instance.targetParameter.c_str(), settings.target) == AE_OK;
    if (!instance.weightParameter.empty()) {
        double value = 0;
        valid =
            valid && ae::Plugin::Graph()->parameterNumber(context, instance.weightParameter.c_str(), &value) == AE_OK;
        settings.weight = static_cast<float>(value);
    }
    const auto status = valid && pose ? ApplyArm(*pose, settings) : SolveStatus::InvalidSettings;
    std::copy_n(savedTarget, 3, settings.target);
    settings.weight = savedWeight;
    instance.status.store(status);
    return status == SolveStatus::Applied || status == SolveStatus::Clamped ||
                   status == SolveStatus::Disabled || status == SolveStatus::AimUnreachable
               ? AE_OK
               : AE_ERR_INVALID_ARGUMENT;
}
uint32_t Explain(void *, void *raw, char *out, uint32_t capacity) {
    return Copy(DescribeStatus(static_cast<Instance *>(raw)->status.load()), out, capacity);
}
uint32_t Describe(void *, const AeGraphNodeView *, char *out, uint32_t capacity) {
    return Copy(
        "bone\tupper\tUpper arm\tExact upper arm bone name\t\t\t\t\tupperarm_l\n"
        "bone\tlower\tForearm\tDirect child of upper arm\t\t\t\t\tlowerarm_l\n"
        "bone\thand\tHand\tDirect child of forearm\t\t\t\t\thand_l\n"
        "bone\tanchor\tAnchor bone\tHand Anchor only: head or another bone outside the arm chain\t\t\t\t\thead\n"
        "bone\tmeasure_head\tHead ruler bone\tEditor distance guide only; does not change the IK anchor\t\t\t\t\thead\n"
        "bool\thead_aim\tHead Aim\tHand Anchor only: solve along the forward ray of the anchor bone\t0\t1\t1\t0\t\n"
        "number\taim_distance\tAim distance\tPreferred distance along the head ray in anchor-local meters\t0\t1000\t0.01\t0.4\t\n"
        "number\taim_x\tHead forward X\tLocal forward direction X\t-1\t1\t0.01\t0\t\n"
        "number\taim_y\tHead forward Y\tLocal forward direction Y\t-1\t1\t0.01\t0\t\n"
        "number\taim_z\tHead forward Z\tLocal forward direction Z\t-1\t1\t0.01\t1\t\n"
        "number\ttarget_x\tTarget X\tMeters; anchor-local offset or skeleton-space target\t-1000\t1000\t0.001\t0.25\t\n"
        "number\ttarget_y\tTarget Y\tMeters\t-1000\t1000\t0.001\t-0.25\t\n"
        "number\ttarget_z\tTarget Z\tMeters\t-1000\t1000\t0.001\t0.35\t\n"
        "number\tpole_x\tElbow direction X\tSkeleton-space or anchor-relative direction\t-1\t1\t0.01\t0\t\n"
        "number\tpole_y\tElbow direction Y\tSkeleton-space direction\t-1\t1\t0.01\t-1\t\n"
        "number\tpole_z\tElbow direction Z\tSkeleton-space or anchor-relative direction\t-1\t1\t0.01\t0\t\n"
        "bool\tpole_anchor\tElbow follows anchor\tHand Anchor only: rotate elbow direction with anchor\t0\t1\t1\t0\t\n"
        "number\tweight\tWeight\tBlend with input animation\t0\t1\t0.01\t1\t\n"
        "number\tmin_bend\tMinimum elbow bend\tDegrees; zero is straight\t0\t179.9\t1\t1\t\n"
        "number\tmax_bend\tMaximum elbow bend\tDegrees\t0\t179.9\t1\t155\t\n"
        "bool\torient_hand\tOrient hand\tApply target rotation\t0\t1\t1\t1\t\n"
        "number\trotation_x\tRotation X\tQuaternion; anchor-relative or skeleton-space\t-1\t1\t0.01\t0\t\n"
        "number\trotation_y\tRotation Y\tQuaternion\t-1\t1\t0.01\t0\t\n"
        "number\trotation_z\tRotation Z\tQuaternion\t-1\t1\t0.01\t0\t\n"
        "number\trotation_w\tRotation W\tQuaternion\t-1\t1\t0.01\t1\t\n"
        "text\ttarget_parameter\tTarget parameter\tOptional Vector3 parameter overriding target or offset\t\t\t\t\t\n"
        "text\tweight_parameter\tWeight parameter\tOptional float parameter overriding weight\t\t\t\t\t\n",
        out, capacity);
}
int Initialize() {
    const auto *graph = ae::Plugin::Graph();
    if (!graph || graph->header.version < AE_GRAPH_POSE_MODIFIER_VERSION ||
        graph->header.structSize < offsetof(AeGraphService, nodeTypeStructSize) + sizeof(graph->nodeTypeStructSize) ||
        graph->nodeTypeStructSize < sizeof(AeGraphNodeType))
        return 1;
    static int anchorMode = 1;
    for (int i = 0; i < 2; ++i) {
        AeGraphNodeType type{};
        type.structSize = sizeof(type);
        type.typeName = i == 0 ? "motionrig.hand_anchor" : "motionrig.two_bone_arm_ik";
        type.user = i == 0 ? &anchorMode : nullptr;
        type.validate = Validate;
        type.create = Create;
        type.clone = Clone;
        type.destroy = Destroy;
        type.step = Step;
        type.explain = Explain;
        type.describe = Describe;
        type.modifyPose = Modify;
        if (graph->registerNodeType(ae::Plugin::Host(), &type) != AE_OK)
            return 1;
    }
    return 0;
}
void Shutdown() {}
const char *const capabilities[]{AE_CAPABILITY_RUNTIME_GRAPH};
} // namespace
AE_DEFINE_PLUGIN("ae.motionrig", "MotionRig", 0U, 1U, 0U, capabilities, Initialize, Shutdown)
