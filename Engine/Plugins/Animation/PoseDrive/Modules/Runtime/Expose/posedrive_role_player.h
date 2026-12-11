// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include "posedrive_interaction_library.h"
#include "posedrive_pose_search_node.h"
#include "posedrive_takedown_set.h"

#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace AE::PoseDrive {

// What one character plays in an interaction, as the animation graph sees it. The graph can only read numbers and play a
// clip, so a role is driven by three graph numbers that the game code writes from what the hub or the flow said (their
// directives: whether the clip is on, where in it, how fast): `<parameters>.active`, `<parameters>.time` and
// `<parameters>.rate`. The role player plays the role's clip when `active` is on, puts it where `time` says, brings it
// back when it drifts, and follows `rate`. It never moves the character: placing the root is the host's (see Audit §21).

/// The graph node type that plays a role.
inline constexpr std::string_view kInteractionRoleNodeType = "posedrive.interaction_role";

struct RoleSettings final {
    /// The interaction set and the role in it this node plays.
    std::string set;
    std::string role;
    /// The start of the names of the graph numbers (`<parameters>.active`, `.time`, `.rate`).
    std::string parameters = "interaction";
    /// How far (seconds) the clip may be from `time` before it is put back.
    float driftSeconds = 0.12F;
    /// The blend when the clip starts; a correction in the middle of the clip cuts.
    float fadeSeconds = 0.15F;
    [[nodiscard]] bool operator==(const RoleSettings&) const noexcept = default;
};

/// The guid of a clip by the id the role names, or 0 when it is not known.
using ClipByName = std::function<ClipGuid(const std::string&)>;

/// A graph number by name, false when the graph has none.
using NumberByName = std::function<bool(const std::string&, double&)>;

/// Why the settings cannot be used (empty: they can): the set is not in the library, has no such role, the role's clip is
/// not known, or a number is out of range or the names are empty.
[[nodiscard]] std::string ValidateRoleSettings(const RoleSettings& settings, const InteractionLibrary& library, const ClipByName& clipOf);

/// Which role of an interaction a node plays now, from the graph number `<parameters>.role` (the role's place in the
/// set, counted from 0) and that role's clip by `clipOf`. 0, with the reason in `note`, when the number is not there
/// or names no role or the clip is not known.
[[nodiscard]] ClipGuid PickInteractionClip(const InteractionSet& set, const std::string& parameters, const ClipByName& clipOf, const NumberByName& number,
                                           std::string& note);

/// Why a node that plays whichever role the graph names cannot be used (empty: it can): the number names, drift and
/// fade, the set is known and names an animation library, and the clip of every role is in that library.
[[nodiscard]] std::string ValidateInteractionNode(const RoleSettings& settings, const InteractionLibrary& library, const ClipByName& clipOf);

/// The graph node type that plays one side of a takedown row.
inline constexpr std::string_view kTakedownRoleNodeType = "posedrive.takedown_role";

/// One side of a takedown row: the row names its attacker and victim roles, and the node says which of the two it plays,
/// so the victim's graph needs no animation of its own, only this node.
struct TakedownRoleSettings final {
    std::string set;
    std::string row;
    /// "attacker" or "victim".
    std::string side;
    /// The start of the graph number names (`<parameters>.active`, `.time`, `.rate`).
    std::string parameters = "takedown";
    float driftSeconds = 0.12F;
    float fadeSeconds = 0.15F;
};

struct ResolvedRole final {
    /// Why the side cannot be played (empty: it can).
    std::string problem;
    /// The settings and clip to make a `RolePlayer` of.
    RoleSettings settings;
    ClipGuid clip = 0U;
};
/// Finds the set, the row and the role of the side in the library and the clip of the role by `clipOf`.
[[nodiscard]] ResolvedRole ResolveTakedownRole(const TakedownRoleSettings& settings, const TakedownLibrary& library, const ClipByName& clipOf);

/// Which of a takedown's clips a node plays now, from the numbers the graph holds: `<parameters>.row` (the row's place in
/// the set, counted from 0; may be left out when the set has one row) and `<parameters>.side` (0 the attacker, 1 the
/// victim). The clip is the role's clip of that row and side, found by `clipOf`. 0, with the reason in `note`, when the
/// numbers are not there or name nothing. When requiredVariant is set, a session may only play that variant, but
/// the original projected row indices still apply.
[[nodiscard]] ClipGuid PickTakedownClip(const TakedownSet& set, const std::string& parameters, const ClipByName& clipOf, const NumberByName& number,
                                        std::string& note, std::string_view requiredVariant = {});

/// Why a node that plays one side of whichever row the graph names cannot be used (empty: it can): the number names, drift
/// and fade as for any role, the set is known and names an animation library, and every clip of every role of every row
/// is in that library (`clipOf` looks clips up in it).
[[nodiscard]] std::string ValidateTakedownNode(const TakedownRoleSettings& settings, const TakedownLibrary& library, const ClipByName& clipOf);

struct RoleInput final {
    bool playing = false;
    ClipGuid playingClip = 0U;
    double playingTimeSeconds = 0.0;
    NumberByName numberParameter;
};

/// Chooses the clip at each step from the graph's numbers (a takedown's row and side); fills `note` when it cannot.
using ClipPicker = std::function<ClipGuid(const NumberByName& number, std::string& note)>;

class RolePlayer final {
public:
    /// `clip` is the role's clip, already resolved.
    RolePlayer(RoleSettings settings, ClipGuid clip);
    /// The clip follows the graph's numbers: the player asks `pick` at every step while it is on.
    RolePlayer(RoleSettings settings, ClipPicker pick);
    /// A change to play, or none to carry on.
    [[nodiscard]] std::optional<Playback> Step(const RoleInput& input);
    /// Why the node does what it does, for tools.
    [[nodiscard]] std::string Explain() const;

private:
    RoleSettings m_settings;
    ClipGuid m_clip = 0U;
    ClipPicker m_pick;
    bool m_active = false;
    bool m_hasTime = false;
    double m_lastTime = 0.0;
    double m_rate = 1.0;
    double m_sentRate = 1.0;
    std::string m_note;
};

} // namespace AE::PoseDrive
