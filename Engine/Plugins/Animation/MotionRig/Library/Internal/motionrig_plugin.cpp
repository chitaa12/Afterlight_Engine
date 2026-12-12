// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#include "ae_plugin.hpp"
#include "motionrig.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <iterator>
#include <utility>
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
    s.poleFrame = Text(node, "pole_frame", "");
    s.avoidBody = Number(node, "avoid_body", 0) >= 0.5F;
    s.face = {Text(node, "face_bone", "head"),
              {Number(node, "face_x", 0), Number(node, "face_y", 0), Number(node, "face_z", 0)},
              Number(node, "face_radius", 0.12F)};
    s.chest = {Text(node, "chest_bone", "chest"),
               {Number(node, "chest_x", 0), Number(node, "chest_y", 0), Number(node, "chest_z", 0)},
               Number(node, "chest_radius", 0.16F)};
    s.forearmRadius = Number(node, "forearm_radius", 0.035F);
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
    ElbowClearanceState clearanceState;
    Instance(void *mode, const AeGraphNodeView *node)
        : settings(Settings(mode, node)), targetParameter(Text(node, "target_parameter", "")),
          weightParameter(Text(node, "weight_parameter", "")) {}
    Instance(const Instance &from)
        : settings(from.settings), targetParameter(from.targetParameter), weightParameter(from.weightParameter),
          status(from.status.load()), clearanceState(from.clearanceState) {}
};
uint32_t Validate(void *mode, const AeGraphNodeView *node, char *out, uint32_t capacity) {
    try {
        const auto s = Settings(mode, node);
        if (s.avoidBody && ((s.face.radius > 0 && s.face.bone.empty()) || (s.chest.radius > 0 && s.chest.bone.empty())))
            return Copy("Choose a bone for each active clearance sphere, or set its radius to zero.", out, capacity);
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
            return Copy("Check finite transforms, weight (0..1), elbow limits, and nonnegative clearance radii.", out, capacity);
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
AeResult Modify(void *, void *raw, const AeGraphStepContext *context, float deltaSeconds, AeGraphPose *pose) {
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
    const auto status = valid && pose ? ApplyArm(*pose, settings, &instance.clearanceState, deltaSeconds)
                                      : SolveStatus::InvalidSettings;
    std::copy_n(savedTarget, 3, settings.target);
    settings.weight = savedWeight;
    instance.status.store(status);
    return status == SolveStatus::Applied || status == SolveStatus::Clamped ||
                   status == SolveStatus::Disabled || status == SolveStatus::AimUnreachable ||
                   status == SolveStatus::ClearanceLimited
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
        "bone\tpole_frame\tElbow frame\tOptional chest or torso bone; elbow direction is local to this bone\t\t\t\t\t\n"
        "bool\tavoid_body\tElbow body clearance\tKeep elbow and forearm clear without moving the hand target\t0\t1\t1\t0\t\n"
        "bone\tface_bone\tFace proxy bone\tBone carrying the face clearance sphere\t\t\t\t\thead\n"
        "number\tface_radius\tFace radius\tLocal meters; zero disables the face sphere\t0\t2\t0.005\t0.12\t\n"
        "number\tface_x\tFace center X\tFace sphere center in bone-local meters\t-2\t2\t0.005\t0\t\n"
        "number\tface_y\tFace center Y\tFace sphere center in bone-local meters\t-2\t2\t0.005\t0\t\n"
        "number\tface_z\tFace center Z\tFace sphere center in bone-local meters\t-2\t2\t0.005\t0\t\n"
        "bone\tchest_bone\tChest proxy bone\tBone carrying the chest clearance sphere\t\t\t\t\tchest\n"
        "number\tchest_radius\tChest radius\tLocal meters; zero disables the chest sphere\t0\t2\t0.005\t0.16\t\n"
        "number\tchest_x\tChest center X\tChest sphere center in bone-local meters\t-2\t2\t0.005\t0\t\n"
        "number\tchest_y\tChest center Y\tChest sphere center in bone-local meters\t-2\t2\t0.005\t0\t\n"
        "number\tchest_z\tChest center Z\tChest sphere center in bone-local meters\t-2\t2\t0.005\t0\t\n"
        "number\tforearm_radius\tForearm radius\tThickness of the forearm clearance capsule in local meters\t0\t1\t0.005\t0.035\t\n"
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
struct TurnInstance {
    PlantedTurnSettings settings;
    PlantedTurnState state;
    std::atomic<SolveStatus> status{SolveStatus::Disabled};
    explicit TurnInstance(PlantedTurnSettings value) : settings(std::move(value)) {}
    TurnInstance(const TurnInstance &from)
        : settings(from.settings), state(from.state), status(from.status.load()) {}
};
PlantedTurnSettings ReadTurnSettings(const AeGraphNodeView *node) {
    PlantedTurnSettings s;
    s.pelvis = Text(node, "pelvis", "hips");
    s.target = Text(node, "target_bone", "LookAt_Target");
    s.stabilize = Text(node, "stabilize", "");
    s.thigh[0] = Text(node, "thigh_l", "upperleg_l");
    s.shin[0] = Text(node, "shin_l", "lowerleg_l");
    s.foot[0] = Text(node, "foot_l", "foot_l");
    s.thigh[1] = Text(node, "thigh_r", "upperleg_r");
    s.shin[1] = Text(node, "shin_r", "lowerleg_r");
    s.foot[1] = Text(node, "foot_r", "foot_r");
    s.up[0] = Number(node, "up_x", 0);
    s.up[1] = Number(node, "up_y", 1);
    s.up[2] = Number(node, "up_z", 0);
    s.forward[0] = Number(node, "forward_x", 0);
    s.forward[1] = Number(node, "forward_y", 0);
    s.forward[2] = Number(node, "forward_z", 1);
    s.startDegrees = Number(node, "start_degrees", 70);
    s.maxDegrees = Number(node, "max_degrees", 30);
    s.speedDegrees = Number(node, "speed_degrees", 90);
    s.step = Number(node, "step", 0) >= 0.5F;
    s.stepTrigger = Number(node, "step_trigger", 18);
    s.stepHeight = Number(node, "step_height", 0.055);
    s.stepDuration = Number(node, "step_duration", 0.30);
    s.weight = Number(node, "weight", 1);
    return s;
}
const char *InvalidTurnSettings(const PlantedTurnSettings &s) {
    const std::string *names[]{&s.pelvis, &s.target, &s.thigh[0], &s.shin[0], &s.foot[0],
                               &s.thigh[1], &s.shin[1], &s.foot[1]};
    for (std::size_t i = 0; i < std::size(names); ++i) {
        if (names[i]->empty())
            return "Choose the pelvis, both direct leg chains and a separate target bone.";
        for (std::size_t j = 0; j < i; ++j)
            if (*names[i] == *names[j])
                return "Choose distinct bones for the planted turn.";
    }
    AeGraphPose empty{sizeof(AeGraphPose), 0, nullptr, nullptr};
    PlantedTurnState unused;
    if (ApplyPlantedTurn(empty, s, unused, 0.0F) == SolveStatus::InvalidSettings)
        return "Check the forward/up axes, weight and turn limits.";
    return nullptr;
}
uint32_t ValidateTurn(void *, const AeGraphNodeView *node, char *out, uint32_t capacity) {
    try {
        if (const char *error = InvalidTurnSettings(ReadTurnSettings(node)))
            return Copy(error, out, capacity);
        return 0;
    } catch (...) {
        return Copy("Planted Turn settings could not be read.", out, capacity);
    }
}
void *CreateTurn(void *, const AeGraphNodeView *node) {
    try {
        auto settings = ReadTurnSettings(node);
        return InvalidTurnSettings(settings) ? nullptr : new TurnInstance(std::move(settings));
    } catch (...) {
        return nullptr;
    }
}
void *CloneTurn(void *, void *raw) {
    try {
        return new TurnInstance(*static_cast<TurnInstance *>(raw));
    } catch (...) {
        return nullptr;
    }
}
void DestroyTurn(void *, void *raw) { delete static_cast<TurnInstance *>(raw); }
AeResult ModifyTurn(void *, void *raw, const AeGraphStepContext *, float dt, AeGraphPose *pose) {
    auto &instance = *static_cast<TurnInstance *>(raw);
    const auto status = pose ? ApplyPlantedTurn(*pose, instance.settings, instance.state, dt)
                             : SolveStatus::InvalidSettings;
    instance.status.store(status);
    return status == SolveStatus::Applied || status == SolveStatus::Clamped || status == SolveStatus::Disabled
        ? AE_OK : AE_ERR_INVALID_ARGUMENT;
}
uint32_t ExplainTurn(void *, void *raw, char *out, uint32_t capacity) {
    switch (static_cast<TurnInstance *>(raw)->status.load()) {
    case SolveStatus::Applied:
        return Copy(static_cast<TurnInstance *>(raw)->settings.step
            ? "Stationary turn step evaluated; the supporting ankle stays planted."
            : "Pelvis turn evaluated; input ankle transforms preserved.", out, capacity);
    case SolveStatus::Clamped: return Copy("Turn limited by stance, leg reach or moving input feet.", out, capacity);
    case SolveStatus::InvalidSkeleton:
        return Copy("Use two distinct thigh-to-shin-to-ankle chains and a target outside the pelvis subtree.", out, capacity);
    default:
        return Copy(DescribeStatus(static_cast<TurnInstance *>(raw)->status.load()), out, capacity);
    }
}
uint32_t DescribeTurn(void *, const AeGraphNodeView *, char *out, uint32_t capacity) {
    return Copy(
        "bone\tpelvis\tPelvis\tJoint above both leg chains; may be the skeleton root\t\t\t\t\thips\n"
        "bone\ttarget_bone\tLook target\tShare the Look At control bone; keep it outside the pelvis subtree\t\t\t\t\tLookAt_Target\n"
        "bone\tstabilize\tPreserve look bone\tOptional head orientation from a preceding Look At\t\t\t\t\t\n"
        "bone\tthigh_l\tLeft thigh\tFirst joint of the left leg chain\t\t\t\t\tupperleg_l\n"
        "bone\tshin_l\tLeft shin\tDirect child of left thigh\t\t\t\t\tlowerleg_l\n"
        "bone\tfoot_l\tLeft ankle\tDirect child of left shin; its input frame stays planted\t\t\t\t\tfoot_l\n"
        "bone\tthigh_r\tRight thigh\tFirst joint of the right leg chain\t\t\t\t\tupperleg_r\n"
        "bone\tshin_r\tRight shin\tDirect child of right thigh\t\t\t\t\tlowerleg_r\n"
        "bone\tfoot_r\tRight ankle\tDirect child of right shin; its input frame stays planted\t\t\t\t\tfoot_r\n"
        "number\tup_x\tUp X\tSkeleton-space vertical axis\t-1\t1\t0.01\t0\t\n"
        "number\tup_y\tUp Y\tSkeleton-space vertical axis\t-1\t1\t0.01\t1\t\n"
        "number\tup_z\tUp Z\tSkeleton-space vertical axis\t-1\t1\t0.01\t0\t\n"
        "number\tforward_x\tForward X\tPelvis-local forward axis\t-1\t1\t0.01\t0\t\n"
        "number\tforward_y\tForward Y\tPelvis-local forward axis\t-1\t1\t0.01\t0\t\n"
        "number\tforward_z\tForward Z\tPelvis-local forward axis\t-1\t1\t0.01\t1\t\n"
        "number\tstart_degrees\tStart yaw\tYaw before the pelvis starts sharing the turn\t0\t149\t1\t70\t\n"
        "number\tmax_degrees\tMaximum pelvis yaw\tContribution before leg reach reduces it\t0\t45\t1\t30\t\n"
        "number\tspeed_degrees\tTurn speed\tMaximum pelvis yaw change in degrees per second\t1\t360\t1\t90\t\n"
        "bool\tstep\tStep to Turn\tLevel stationary stance only; lift and replant one foot at a time\t0\t1\t1\t0\t\n"
        "number\tstep_trigger\tStep threshold\tDegrees between the planted foot and requested stance\t4\t30\t1\t18\t\n"
        "number\tstep_height\tStep lift\tMetres above the input ankle plane; no terrain query\t0.005\t0.15\t0.005\t0.055\t\n"
        "number\tstep_duration\tStep duration\tSeconds for one foot to swing and replant\t0.15\t1\t0.05\t0.3\t\n"
        "number\tweight\tWeight\tScale the pelvis contribution without blending away the ankle plants\t0\t1\t0.01\t1\t\n",
        out, capacity);
}
struct EyeInstance {
    EyeFocusSettings settings;
    EyeFocusState state;
    std::atomic<SolveStatus> status{SolveStatus::Disabled};
    explicit EyeInstance(EyeFocusSettings value) : settings(std::move(value)) {}
    EyeInstance(const EyeInstance &from)
        : settings(from.settings), state(from.state), status(from.status.load()) {}
};
EyeFocusSettings ReadEyeSettings(const AeGraphNodeView *node) {
    EyeFocusSettings s;
    s.head = Text(node, "head", "head");
    s.target = Text(node, "target_bone", "LookAt_Target");
    s.eye[0] = Text(node, "eye_l", "eye_l");
    s.eye[1] = Text(node, "eye_r", "eye_r");
    const char *const keys[4][3]{{"forward_x", "forward_y", "forward_z"}, {"up_x", "up_y", "up_z"},
                                {"left_x", "left_y", "left_z"}, {"right_x", "right_y", "right_z"}};
    float *const axes[]{s.forward, s.up, s.optical[0], s.optical[1]};
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 3; ++j)
            axes[i][j] = Number(node, keys[i][j], axes[i][j]);
    s.yawDegrees = Number(node, "yaw_degrees", s.yawDegrees);
    s.pitchDegrees = Number(node, "pitch_degrees", s.pitchDegrees);
    s.convergenceDegrees = Number(node, "convergence_degrees", s.convergenceDegrees);
    s.response = Number(node, "response", s.response);
    s.weight = Number(node, "weight", s.weight);
    return s;
}
bool ValidEyeSettings(const EyeFocusSettings &s) {
    if (s.head == s.eye[0] || s.head == s.eye[1] || s.target == s.head ||
        s.target == s.eye[0] || s.target == s.eye[1])
        return false;
    AeGraphPose empty{sizeof(AeGraphPose), 0, nullptr, nullptr};
    EyeFocusState unused;
    return ApplyEyeFocus(empty, s, unused, 0) != SolveStatus::InvalidSettings;
}
uint32_t ValidateEye(void *, const AeGraphNodeView *node, char *out, uint32_t capacity) {
    try {
        if (ValidEyeSettings(ReadEyeSettings(node)))
            return 0;
        return Copy("Choose distinct head, target and eye bones. Check the local axes, weight and gaze limits.", out, capacity);
    } catch (...) {
        return Copy("Eye Focus settings could not be read.", out, capacity);
    }
}
void *CreateEye(void *, const AeGraphNodeView *node) {
    try {
        auto settings = ReadEyeSettings(node);
        return ValidEyeSettings(settings) ? new EyeInstance(std::move(settings)) : nullptr;
    } catch (...) {
        return nullptr;
    }
}
void *CloneEye(void *, void *raw) {
    try {
        return new EyeInstance(*static_cast<EyeInstance *>(raw));
    } catch (...) {
        return nullptr;
    }
}
void DestroyEye(void *, void *raw) { delete static_cast<EyeInstance *>(raw); }
AeResult ModifyEye(void *, void *raw, const AeGraphStepContext *, float dt, AeGraphPose *pose) {
    auto &instance = *static_cast<EyeInstance *>(raw);
    const auto status = pose ? ApplyEyeFocus(*pose, instance.settings, instance.state, dt) : SolveStatus::InvalidSettings;
    instance.status.store(status);
    // Optional modifier: on rigs without the two weighted eye bones, keep upstream playback running.
    return status == SolveStatus::InvalidSettings ? AE_ERR_INVALID_ARGUMENT : AE_OK;
}
uint32_t ExplainEye(void *, void *raw, char *out, uint32_t capacity) {
    switch (static_cast<EyeInstance *>(raw)->status.load()) {
    case SolveStatus::Applied: return Copy("Both eyes track the shared target; head pose preserved.", out, capacity);
    case SolveStatus::Clamped: return Copy("Gaze is limited or returning to the input pose.", out, capacity);
    case SolveStatus::MissingBone: return Copy("Eye Focus needs two named eye bones, a head and a separate target; pose unchanged.", out, capacity);
    case SolveStatus::InvalidSkeleton: return Copy("Use independent eye bones under the head and a target outside it; pose unchanged.", out, capacity);
    default: return Copy(DescribeStatus(static_cast<EyeInstance *>(raw)->status.load()), out, capacity);
    }
}
uint32_t DescribeEye(void *, const AeGraphNodeView *, char *out, uint32_t capacity) {
    return Copy(
        "bone\thead\tHead\tHead frame after upstream body motion\t\t\t\t\thead\n"
        "bone\ttarget_bone\tLook target\tUse the same detached bone as Look At\t\t\t\t\tLookAt_Target\n"
        "bone\teye_l\tLeft eye\tAn independently weighted eye bone under the head\t\t\t\t\teye_l\n"
        "bone\teye_r\tRight eye\tAn independently weighted eye bone under the head\t\t\t\t\teye_r\n"
        "number\tforward_x\tHead forward X\tHead-local forward\t-1\t1\t0.01\t0\t\n"
        "number\tforward_y\tHead forward Y\tHead-local forward\t-1\t1\t0.01\t0\t\n"
        "number\tforward_z\tHead forward Z\tHead-local forward\t-1\t1\t0.01\t1\t\n"
        "number\tup_x\tHead up X\tHead-local up\t-1\t1\t0.01\t0\t\n"
        "number\tup_y\tHead up Y\tHead-local up\t-1\t1\t0.01\t1\t\n"
        "number\tup_z\tHead up Z\tHead-local up\t-1\t1\t0.01\t0\t\n"
        "number\tleft_x\tLeft optical X\tLeft eye-local optical axis\t-1\t1\t0.01\t0\t\n"
        "number\tleft_y\tLeft optical Y\tLeft eye-local optical axis\t-1\t1\t0.01\t0\t\n"
        "number\tleft_z\tLeft optical Z\tLeft eye-local optical axis\t-1\t1\t0.01\t1\t\n"
        "number\tright_x\tRight optical X\tRight eye-local optical axis\t-1\t1\t0.01\t0\t\n"
        "number\tright_y\tRight optical Y\tRight eye-local optical axis\t-1\t1\t0.01\t0\t\n"
        "number\tright_z\tRight optical Z\tRight eye-local optical axis\t-1\t1\t0.01\t1\t\n"
        "number\tyaw_degrees\tShared yaw limit\tDegrees from head forward\t0\t60\t1\t30\t\n"
        "number\tpitch_degrees\tShared pitch limit\tDegrees from head level\t0\t45\t1\t20\t\n"
        "number\tconvergence_degrees\tConvergence limit\tMaximum degrees from shared direction per eye; zero is parallel\t0\t15\t0.5\t6\t\n"
        "number\tresponse\tResponse\tEasing rate per second; zero snaps when playing\t0\t120\t1\t18\t\n"
        "number\tweight\tWeight\tBlend from the incoming eye pose\t0\t1\t0.01\t1\t\n",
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
    AeGraphNodeType turn{};
    turn.structSize = sizeof(turn);
    turn.typeName = "motionrig.planted_turn";
    turn.validate = ValidateTurn;
    turn.create = CreateTurn;
    turn.clone = CloneTurn;
    turn.destroy = DestroyTurn;
    turn.step = Step;
    turn.explain = ExplainTurn;
    turn.describe = DescribeTurn;
    turn.modifyPose = ModifyTurn;
    if (graph->registerNodeType(ae::Plugin::Host(), &turn) != AE_OK)
        return 1;
    AeGraphNodeType eye{};
    eye.structSize = sizeof(eye);
    eye.typeName = "motionrig.eye_focus";
    eye.validate = ValidateEye;
    eye.create = CreateEye;
    eye.clone = CloneEye;
    eye.destroy = DestroyEye;
    eye.step = Step;
    eye.explain = ExplainEye;
    eye.describe = DescribeEye;
    eye.modifyPose = ModifyEye;
    if (graph->registerNodeType(ae::Plugin::Host(), &eye) != AE_OK)
        return 1;
    return 0;
}
void Shutdown() {}
const char *const capabilities[]{AE_CAPABILITY_RUNTIME_GRAPH};
} // namespace
AE_DEFINE_PLUGIN("ae.motionrig", "MotionRig", 0U, 1U, 0U, capabilities, Initialize, Shutdown)
