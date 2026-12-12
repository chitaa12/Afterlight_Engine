// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include <atomic>
#include <cstdint>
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

namespace AE::Core {
struct TransformPose;
}

namespace AE::Scene {
struct SkeletonBone;

// The seam through which a plugin supplies a graph node. An External node names a type; the type, registered here by
// the plugin that owns it, decides each step which animation the node plays and where in it. The engine does the rest
// the way it does for a Clip node: it samples the clip, conforms it to the skeleton, mixes root motion, fires the clip's
// events and fades from the animation it leaves. An optional modifier instead transforms the pose of its single input.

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

/// One node's live state and decisions.
class IAnimationExternalNodeInstance : public IAnimationExternalInstance {
public:
    /// Called once per graph step. Returns the animation to switch to, or nothing to carry on with the current one.
    [[nodiscard]] virtual std::optional<AnimationExternalPlayback> Step(const AnimationExternalContext& context) = 0;
    [[nodiscard]] virtual bool IsPoseModifier() const noexcept { return false; }
    virtual void ModifyPose(const AnimationExternalContext&, std::span<const SkeletonBone>,
                            std::span<Core::TransformPose>) {}
    /// Why the node is doing what it is, in a line, for tools. Empty when it has nothing to say.
    [[nodiscard]] virtual std::string Explain() const {
        return {};
    }
};

/// A kind of External node. Registered by the plugin that provides it.
class IAnimationExternalNodeType {
public:
    virtual ~IAnimationExternalNodeType() = default;
    /// The name nodes refer to it by (`AnimationGraphNode::externalType`).
    [[nodiscard]] virtual std::string_view TypeName() const noexcept = 0;
    /// Why `node`'s settings are not usable, or empty when they are.
    [[nodiscard]] virtual std::string Validate(const AnimationGraphNode& node) const = 0;
    /// A new instance for `node`, or null when it cannot be made (the node then shows no pose).
    [[nodiscard]] virtual std::unique_ptr<IAnimationExternalNodeInstance> Create(const AnimationGraphNode& node) const = 0;
    [[nodiscard]] virtual bool IsPoseModifier() const noexcept { return false; }
    /// The settings an author can set on `node`, for the editor. They may depend on the node's own settings (the rows
    /// of an interaction depend on which set is chosen). Empty when the type does not describe them.
    [[nodiscard]] virtual std::vector<AnimationExternalField> Fields(const AnimationGraphNode& node) const {
        static_cast<void>(node);
        return {};
    }
    [[nodiscard]] virtual bool OfferedInPalette() const noexcept { return true; }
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

/// The settings a plugin's type describes as text (one line per setting, fields separated by a tab; see ae_graph.h):
/// kind, name, label, tooltip, minimum, maximum, step, defaultNumber, defaultText, then the choices. A line that is
/// not a setting (unknown kind, no name, a name already given, too few fields) is left out; at most
/// `kMaximumAnimationExternalParameters` settings and 256 choices each are kept.
[[nodiscard]] std::vector<AnimationExternalField> ParseAnimationExternalFields(std::string_view text);

/// What an author reads for a type: its name without the plugin's prefix (everything up to the last '.'), with the
/// underscores as spaces and each word capitalised, with an explicit alias for legacy display naming. The type's own name
/// is still what a graph file holds.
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
