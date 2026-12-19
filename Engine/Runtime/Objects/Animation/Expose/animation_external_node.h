// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include "character_animation_motion.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "animation_graph_component.h"
#include "asset_guid.h"
#include "entity.h"
#include "quaternion.h"
#include "vector2.h"

namespace AE::Core {
struct TransformPose;
}

namespace AE::Scene {
struct SkeletonBone;

// The seam through which a plugin supplies a graph node. An External node names a type; the type, registered here by
// the plugin that owns it, decides each step which animation the node plays and where in it. The engine does the rest
// the way it does for a Clip node: it samples the clip, conforms it to the skeleton, mixes root motion, fires the clip's
// events and fades from the animation it leaves. An optional modifier instead transforms the pose of its single input.

/// Snapshot of the selected collider in skeletal pose space. No live scene pointers may escape into a plugin.
struct AnimationSceneGripTarget final {
    Math::Vector3 center{};
    float radius = 0.0F;
    Math::Quaternion rotation{};
    Math::Vector3 halfExtents{};
    float height = 0.0F;
    std::uint32_t shape = 1U;
    // Optional two-sided triangle contact (signed where the mesh encloses a volume).
    // Arguments and distance are in skeletal pose meters. Owns the immutable geometry for this step.
    std::function<float(Math::Vector3, Math::Vector3, Math::Vector3*)> sampleMesh;
    Entity sourceEntity = kInvalidEntity;
    std::uint64_t meshRevision = 0;
    float meshBasis[9]{};
};

/// Captured before graph evaluation from the controller's actual static floor.
/// Tokens identify a binding only within this live graph. No world references.
struct AnimationTerrainHit final {
    Entity surface;
    Math::Vector3 position, normal;
};
struct AnimationGroundFrame final {
    Entity skeleton{}, support{};
    Math::Vector3 position{};
    Math::Quaternion rotation{};
    float scale = 1.F, groundY = 0.F;
    Math::Vector2 minXZ{}, maxXZ{};
    float stepSeconds = 0.F;
    bool levelBox = true;
    std::function<std::optional<AnimationTerrainHit>(Math::Vector3, float)> terrainDown{};
};

struct AnimationFootWeights final {
    float left = -1.F, right = -1.F;
};

struct AnimationLookTarget final {
    Math::Vector3 position{};
    std::int32_t aimedBone = -1, targetBone = -1;
    float alpha = 0.F;
};

/// What a type is told each step.
struct AnimationExternalContext final {
    const AnimationGraphNode& node;
    /// The graph's parameters (read only; the type reads what its settings name).
    const std::vector<AnimationParameter>& parameters;
    float deltaSeconds = 0.0F;
    /// What the node is playing now; an invalid guid before it has played anything.
    Asset::AssetGuid playingClip{};
    double playingTimeSeconds = 0.0;
    bool playing = false;
    /// The actual AnimationGraph component's entity while the game runs; never supplied by preview playback.
    Entity liveOwner = kInvalidEntity;
    std::optional<AnimationSceneGripTarget> targetPrimitive;
    const AnimationGroundFrame* ground = nullptr;
    AnimationFootWeights contacts{};
    std::optional<AnimationLookTarget> lookTarget{};
    const CharacterAnimationMotion* controllerMotion = nullptr;
};

/// What a type asks the node to play. Returned only when it wants a change; no answer means "keep going".
struct AnimationExternalPlayback final {
    Asset::AssetGuid clip{};
    /// Where in the clip to be, in seconds.
    double timeSeconds = 0.0;
    float speed = 1.0F;
    bool loop = true;
    /// How long to fade from what was playing (0 cuts).
    float fadeSeconds = 0.2F;
    bool rateOnly = false;
    bool poseSettle = false;
    bool plantedSettle = false;
    bool keepSettleFacing = false;
};

/// One setting a type offers an author, so the editor can show a control for it instead of a bare name. A type that
/// describes none still works (its settings are then only what the file holds).
struct AnimationExternalField final {
    enum class Kind : std::uint8_t {
        /// A number, shown as a number field between `minimum` and `maximum`.
        Number = 0,
        /// A switch.
        Bool,
        /// Free text.
        Text,
        /// One of `choices` (stored as text); the empty text is "none".
        Choice,
        /// A bone name chosen from the preview skeleton. Stored as text.
        Bone,
        /// A saved setting which must not appear as a raw editor row in this mode.
        Hidden,
    };
    /// The name the setting has in the node (`AnimationExternalParameter::name`).
    std::string name;
    /// What the author reads next to the control; the name when empty.
    std::string label;
    std::string tooltip;
    Kind kind = Kind::Text;
    std::vector<std::string> choices;
    float minimum = -1000000.0F;
    float maximum = 1000000.0F;
    float step = 0.01F;
    /// What a new node starts with.
    float defaultNumber = 0.0F;
    std::string defaultText;

    [[nodiscard]] bool operator==(const AnimationExternalField&) const = default;
};

// Host bridge for optional ground root-motion modifiers. No live scene pointers.
struct AnimationRootWarpWindow final {
    double startSeconds{}, endSeconds{};
    Math::Vector2 markerOffset{};
    float markerYawOffset{};
};
enum class AnimationRootWarpStatus : std::uint32_t { Waiting, Moving, Aligned, Blocked, OutOfRange, Unavailable };
struct AnimationRootWarpFrame final {
    double before{}, now{};
    float deltaSeconds{};
    Math::Vector2 rawBefore{}, rawNow{}, rawEnd{}, actor{}, target{};
    float actorYaw{}, targetYaw{}, skeletonYaw{}, skeletonScale{};
    Asset::AssetGuid clip{};
    bool valid{};
};
struct AnimationRootWarpOutput final {
    AnimationRootWarpStatus status = AnimationRootWarpStatus::Unavailable;
    Math::Vector2 worldDelta{};
    float yaw{};
};

/// One node's live state and decisions.
class IAnimationExternalNodeInstance : public IAnimationExternalInstance {
public:
    /// Called once per graph step. Returns the animation to switch to, or nothing to carry on with the current one.
    [[nodiscard]] virtual std::optional<AnimationExternalPlayback> Step(const AnimationExternalContext& context) = 0;
    [[nodiscard]] virtual bool IsPoseModifier() const noexcept { return false; }
    [[nodiscard]] virtual bool IsRootWarp() const noexcept { return false; }
    [[nodiscard]] virtual bool WaitsForRootWarp() const noexcept { return false; }
    [[nodiscard]] virtual std::optional<AnimationRootWarpWindow> RootWarpWindow() { return std::nullopt; }
    [[nodiscard]] virtual AnimationRootWarpOutput StepRootWarp(const AnimationRootWarpFrame&) { return {}; }
    virtual void ModifyPose(const AnimationExternalContext&, std::span<const SkeletonBone>,
                            std::span<Core::TransformPose>) {}
    /// Why the node is doing what it is, in a line, for tools. Empty when it has nothing to say.
    [[nodiscard]] virtual std::string Explain() const {
        return {};
    }
};

struct AnimationExternalPresentation final {
    std::string_view displayName, category, sceneTargetLabel;
    enum class Icon : std::uint32_t { Default, HandAnchor, TwoBoneIK, Turn, Eye, Grip, Collider, Marker };
    enum class Target : std::uint32_t { None, Transform, Surface };
    Icon icon = Icon::Default;
    Target target = Target::None;
};

struct AnimationRootRouteFit final {
    std::span<const MantleRootKey> samples;
    Math::Vector3 start{}, landing{}, forward{};
};

struct AnimationCharacterRouteHit final {
    Entity entity = kInvalidEntity;
    Math::Vector3 position{}, normal{};
    float travel{};
};
struct AnimationCharacterRouteRequest final {
    Math::Vector3 start{}, half{}, forward{};
    bool canMantle{};
    std::function<bool(Math::Vector3)> occupied;
    std::function<std::optional<AnimationCharacterRouteHit>(Math::Vector3,Math::Vector3,float)> sweep;
    std::function<std::optional<std::array<Math::Vector3,2>>(Entity)> staticBounds;
    std::function<bool(Entity,Math::Vector3,Math::Vector3)> supported;
};
enum class AnimationCharacterRouteResult { Invalid, NoObstacle, Unsupported, OutsideReach, NoLanding, Accepted };
struct AnimationCharacterRoute final {
    AnimationCharacterRouteResult result{};
    Entity obstacle = kInvalidEntity, support = kInvalidEntity;
    std::optional<Math::Vector3> probeEnd, obstacleCenter, landing, blocked;
    Math::Vector3 obstacleHalf{};
    bool mantle{};
    float apexY{}, duration{};
};

struct AnimationSetupBone final {
    std::string name;
    std::int32_t parent = -1;
    Math::Vector3 position{};
    Math::Quaternion rotation{};
};
enum class AnimationSetupAction : std::uint32_t { Stance=1, Left=2, Right=4 };
struct AnimationSetupRig final {
    std::span<const AnimationSetupBone> bones;
    std::function<std::int32_t(std::string_view)> role;
};
struct AnimationSetupPlan final {
    std::vector<AnimationExternalParameter> values;
    std::string message;
};

enum class AnimationOverlayTone : std::uint32_t { Info, Good, Warn, Error, Dim };
struct AnimationGuideLine final {
    std::uint32_t from{}, to{}, measureFrom{}, measureTo{};
    AnimationOverlayTone tone{};
    bool dashed{}, dotFrom{}, dotTo{};
    float minimumLength{};
    std::string label;
};
struct AnimationTargetRotation final {
    std::string frameBone, pivotBone;
    std::array<std::string, 4> keys;
    Math::Quaternion rotation;
};

struct AnimationJointGuide final {
    std::uint32_t from{}, to{};
    AnimationOverlayTone tone{};
};
struct AnimationTargetGuide final {
    std::string label, frameBone, distanceKey;
    std::array<std::string,3> measureBones, offsetKeys;
    Math::Vector3 offset{}, aimAxis{};
    float aimDistance{}, sphereRadius{};
    std::vector<AnimationGuideLine> lines;
    std::optional<AnimationTargetRotation> rotation;
    bool canTranslate = true;
};

struct AnimationOverlayCommand final {
    enum class Kind { Line, Box, Cross } kind{};
    Math::Vector3 a{}, b{};
    AnimationOverlayTone tone{};
    float pixels{}, size{};
};
struct AnimationOverlayLabel final {
    std::string text;
    AnimationOverlayTone tone{};
};
struct AnimationRouteOverlay final {
    std::vector<AnimationOverlayCommand> commands;
    AnimationOverlayLabel title;
    std::vector<AnimationOverlayLabel> labels;
};
struct AnimationRoutePolicy final {
    bool debug{}, authoredRoot{}, plantHands{};
    std::string rootBone;
    std::array<std::string,2> wrists;
    float reach{}, inset{}, lift{}, maxAdjustment{};
};
struct AnimationContactMarker final { std::string name; double seconds{}; };
struct AnimationSurfaceHit final {
    Entity entity = kInvalidEntity;
    Math::Vector3 position{}, normal{};
};
struct AnimationSurfaceContactRequest final {
    Entity surface = kInvalidEntity;
    Math::Vector3 characterStart{}, forward{}, authoredPoint{};
    float surfaceTop{}, probeReach{};
    std::function<std::optional<AnimationSurfaceHit>(Math::Vector3,Math::Vector3,float)> raycast;
};
struct AnimationContactWindow final { float start{}, end{}, blend{}; };

/// A kind of External node. Registered by the plugin that provides it.
class IAnimationExternalNodeType {
public:
    virtual ~IAnimationExternalNodeType() = default;
    /// The name nodes refer to it by (`AnimationGraphNode::externalType`).
    [[nodiscard]] virtual std::string_view TypeName() const noexcept = 0;
    [[nodiscard]] virtual AnimationExternalPresentation Presentation() const noexcept { return {}; }
    [[nodiscard]] virtual std::optional<AnimationTargetGuide> TargetGuide(const AnimationGraphNode&) const {
        return std::nullopt;
    }
    [[nodiscard]] virtual std::uint32_t SetupActions() const noexcept { return 0; }
    [[nodiscard]] virtual AnimationSetupPlan QuickSetup(const AnimationSetupRig&, AnimationSetupAction) const { return {}; }
    [[nodiscard]] virtual AnimationRoutePolicy RoutePolicy(const AnimationGraphNode&) const { return {}; }
    [[nodiscard]] virtual std::optional<AnimationContactWindow> ContactWindow(
        const AnimationGraphNode&,double,std::span<const AnimationContactMarker>) const { return std::nullopt; }
    [[nodiscard]] virtual bool CanPlanCharacterRoute() const noexcept { return false; }
    [[nodiscard]] virtual AnimationCharacterRoute PlanCharacterRoute(
        const AnimationGraphNode&, const AnimationCharacterRouteRequest&) const { return {}; }
    [[nodiscard]] virtual std::optional<AnimationRouteCurve> RouteCurve(const AnimationGraphNode&) const {
        return std::nullopt;
    }
    [[nodiscard]] virtual std::optional<Math::Vector3> SurfaceContact(
        const AnimationGraphNode&,const AnimationSurfaceContactRequest&) const { return std::nullopt; }
    [[nodiscard]] virtual AnimationRouteOverlay RouteOverlay(const TraversalDebugTrace&) const { return {}; }
    [[nodiscard]] virtual bool PrefersMeshSurface(const AnimationGraphNode&) const { return false; }
    [[nodiscard]] virtual bool CanFitRootRoute() const noexcept { return false; }
    [[nodiscard]] virtual std::vector<MantleRootKey> FitRootRoute(
        const AnimationGraphNode&, const AnimationRootRouteFit&) const { return {}; }
    /// Why `node`'s settings are not usable, or empty when they are.
    [[nodiscard]] virtual std::string Validate(const AnimationGraphNode& node) const = 0;
    /// A new instance for `node`, or null when it cannot be made (the node then shows no pose).
    [[nodiscard]] virtual std::unique_ptr<IAnimationExternalNodeInstance> Create(const AnimationGraphNode& node) const = 0;
    [[nodiscard]] virtual bool IsPoseModifier() const noexcept { return false; }
    [[nodiscard]] virtual bool IsRootWarp() const noexcept { return false; }
    /// The settings an author can set on `node`, for the editor. They may depend on the node's own settings (the rows
    /// of an interaction depend on which set is chosen). Empty when the type does not describe them.
    [[nodiscard]] virtual std::vector<AnimationExternalField> Fields(const AnimationGraphNode& node) const {
        static_cast<void>(node);
        return {};
    }
    [[nodiscard]] virtual bool OfferedInPalette() const noexcept { return true; }
    [[nodiscard]] virtual bool WantsFootContact() const noexcept { return false; }
    [[nodiscard]] virtual bool AcceptsRestPose() const noexcept { return false; }
    [[nodiscard]] virtual std::vector<AnimationJointGuide> JointGuides(
        const AnimationGraphNode&, std::span<const SkeletonBone>) const { return {}; }
};

/// The types plugins have registered. Thread-safe.
class AnimationExternalNodeRegistry final {
public:
    /// False when a type of that name is registered already or the name is empty.
    [[nodiscard]] bool Register(std::shared_ptr<const IAnimationExternalNodeType> type);
    /// Removes the type with this name; false when there is none.
    bool Unregister(std::string_view typeName);
    [[nodiscard]] std::shared_ptr<const IAnimationExternalNodeType> Find(std::string_view typeName) const;
    [[nodiscard]] std::size_t Count() const;
    /// Changes only when a type is added or removed. Lets graphs notice reloads without per-frame lookups.
    [[nodiscard]] std::uint64_t Revision() const noexcept { return m_revision.load(std::memory_order_acquire); }
    /// The names of the registered types, in order.
    [[nodiscard]] std::vector<std::string> Names() const;

private:
    mutable std::mutex m_mutex;
    std::atomic<std::uint64_t> m_revision{1U};
    std::unordered_map<std::string, std::shared_ptr<const IAnimationExternalNodeType>> m_types;
};

/// The registry graphs evaluate against.
[[nodiscard]] AnimationExternalNodeRegistry& AnimationExternalNodes();

/// Why an External node's settings are unusable according to its registered type; empty when they are fine, and
/// also when no type of that name is registered (a graph authored with a plugin that is not loaded is not broken).
[[nodiscard]] std::string ValidateAnimationExternalNode(const AnimationGraphNode& node);

/// The settings the node's type offers (empty for a node that is not External, or whose type is not registered).
[[nodiscard]] std::vector<AnimationExternalField> DescribeAnimationExternalNode(const AnimationGraphNode& node);

/// Separate budgets let alternate-mode hidden markers coexist with every edit control.
inline constexpr std::size_t kMaximumAnimationExternalVisibleFields = 64U;
inline constexpr std::size_t kMaximumAnimationExternalHiddenFields = 64U;

/// The settings a plugin's type describes as text (one line per setting, fields separated by a tab; see ae_graph.h):
/// kind, name, label, tooltip, minimum, maximum, step, defaultNumber, defaultText, then the choices. A line that is
/// not a setting (unknown kind, no name, a name already given, too few fields) is left out.
/// Visible descriptors and hidden markers have independent limits; each descriptor keeps up to 256 choices.
[[nodiscard]] std::vector<AnimationExternalField> ParseAnimationExternalFields(std::string_view text);

/// What an author reads for a type: its name without the plugin's prefix (everything up to the last '.'), with the
/// underscores as spaces and each word capitalised, with an explicit alias for legacy display naming. The type's own name
/// is still what a graph file holds.
[[nodiscard]] std::string AnimationExternalFallbackName(std::string_view typeName);
[[nodiscard]] std::string AnimationExternalDisplayName(std::string_view typeName);

/// A new External node of the type, with every setting its type describes at its default. False when no such type is
/// registered.
[[nodiscard]] bool InitializeAnimationExternalNode(AnimationGraphNode& node, std::string_view typeName);

/// What `field` is set to on the node (its default when the node holds no value, or one of another kind).
[[nodiscard]] float AnimationExternalNumber(const AnimationGraphNode& node, const AnimationExternalField& field);
[[nodiscard]] std::string AnimationExternalText(const AnimationGraphNode& node, const AnimationExternalField& field);

/// Sets what `field` holds, adding the setting when the node has none. For a Number and a Bool `number` is used, for a
/// Text and a Choice `text`. False when the node is not External or is at the limit of settings.
bool SetAnimationExternalSetting(AnimationGraphNode& node, const AnimationExternalField& field, float number, const std::string& text);

/// The explanation the node's instance gives, or empty (not External, not stepped yet, or nothing to say).
[[nodiscard]] std::string ExplainAnimationExternalNode(const AnimationGraphComponent& tree, std::uint32_t nodeId);

} // namespace AE::Scene
