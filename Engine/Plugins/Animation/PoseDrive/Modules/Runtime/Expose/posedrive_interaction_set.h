// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include "posedrive_pair_math.h"
#include "posedrive_traversal_rules.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace AE::PoseDrive {

// An interaction set is what two or more characters do together, as data: each role plays one clip, has an anchor (the
// place and facing the clip is built around, in the clip's own root frame) and contact points (where the character
// touches the other one), and links say which contacts of which roles meet. The start conditions say when the set
// fits: ranges of numbers about the partner (`partner.*`, measured from the two characters' poses) or any number the
// graph supplies. Nothing here knows what a handshake, a throw or a hug is: roles, clips, anchors, contacts and ranges
// are all the author's. The file is `.asset`.

inline constexpr std::uint32_t kInteractionSchemaVersion = 1U;
inline constexpr std::size_t kMinimumInteractionRoles = 2U;
inline constexpr std::size_t kMaximumInteractionRoles = 8U;
inline constexpr std::size_t kMaximumRoleContacts = 16U;
inline constexpr std::size_t kMaximumContactLinks = 64U;
inline constexpr std::size_t kMaximumStartConditions = 16U;
inline constexpr std::size_t kMaximumInteractionFileBytes = 1024U * 1024U;
inline constexpr std::size_t kMaximumClipIdBytes = 256U;

/// A point on a character, in the frame of the clip's root.
struct InteractionContact final {
    std::string id;
    Math::Vector3 position;
    [[nodiscard]] bool operator==(const InteractionContact&) const noexcept = default;
};

struct InteractionRole final {
    std::string id;
    /// The id of the clip this role plays (a clip of the animation library the interaction is used with).
    std::string clip;
    /// Where the clip is built around, in the clip's root frame.
    PlanarPose anchor;
    std::vector<InteractionContact> contacts;
    [[nodiscard]] bool operator==(const InteractionRole&) const noexcept = default;
};

/// Two contacts of two different roles that should meet; `weight` says how much it matters when they cannot all meet.
struct ContactLink final {
    std::string fromRole;
    std::string fromContact;
    std::string toRole;
    std::string toContact;
    float weight = 1.0F;
    [[nodiscard]] bool operator==(const ContactLink&) const noexcept = default;
};

/// The part of the clip over which the last offset to the anchors is worked off (0 to 1 of the clip's length).
struct CorrectionWindow final {
    float from = 0.0F;
    float to = 1.0F;
    [[nodiscard]] bool operator==(const CorrectionWindow&) const noexcept = default;
};

/// Why `path` cannot be a library path (empty: it can, or it is empty = none chosen): at most 260 bytes, no control
/// characters, not absolute, no ".." part, ending in ".acast".
[[nodiscard]] std::string LibraryPathProblem(const std::string& path);

struct InteractionSet final {
    std::string id;
    /// The animation library (a project path such as "Animations/moves.asset") whose clips the roles name; empty
    /// when none is chosen yet. A node that plays the set needs only the set. (A takedown's row pair leaves it empty:
    /// the takedown holds the library.)
    std::string library;
    /// The role of the character that starts it; empty: the first role.
    std::string leader;
    std::vector<InteractionRole> roles;
    std::vector<ContactLink> links;
    /// The situations in which the set can start, all of which must hold (a traversal rule's conditions: same shape).
    std::vector<TraversalCondition> start;
    CorrectionWindow correction;
    [[nodiscard]] bool operator==(const InteractionSet&) const noexcept = default;
};

/// The numbers about the partner a start condition can read, measured from the leader's pose to the partner's:
/// `partner.distance` (metres on the ground), `partner.height` (the partner above the leader), `partner.bearing`
/// (where the partner is, relative to the way the leader faces, radians, positive toward the leader's right) and
/// `partner.facing` (the way the partner faces relative to the leader, radians). Two more are the same without the
/// side, so one range covers both: `partner.angle` (the size of the bearing, 0 to pi: ahead is small, behind is large)
/// and `partner.turn` (the size of the facing, 0 to pi: facing away is small, facing each other is large).
[[nodiscard]] bool IsPartnerName(std::string_view name) noexcept;

enum class InteractionCode : std::uint8_t {
    Valid = 0,
    FileTooLarge,
    ParseError,
    WrongType,
    MissingField,
    UnknownField,
    OutOfRange,
    Invalid,
};

struct InteractionResult final {
    InteractionCode code = InteractionCode::Invalid;
    /// The offending field, as a path, when there is one.
    std::string field;
    std::string message;
    [[nodiscard]] bool IsValid() const noexcept {
        return code == InteractionCode::Valid;
    }
};

/// Why the set cannot be used (empty: it can): ids, 2 to 8 roles with distinct ids and a clip each, finite anchors,
/// contacts with distinct ids per role, links between two different roles that exist and name contacts they have,
/// start conditions that are well formed (and a `partner.` name that exists), a window inside 0 to 1, a leader that is a
/// role.
[[nodiscard]] std::string ValidateInteractionSet(const InteractionSet& set);

/// Strict: unknown fields, wrong types and everything `ValidateInteractionSet` refuses are errors.
[[nodiscard]] InteractionResult ParseInteractionSet(std::string_view jsonText, InteractionSet& out);
/// The JSON `ParseInteractionSet` reads back (the set must be valid).
[[nodiscard]] std::string WriteInteractionSetJson(const InteractionSet& set);

/// The role of that id, or null.
[[nodiscard]] const InteractionRole* FindRole(const InteractionSet& set, std::string_view roleId) noexcept;
/// The contact of that id on a role, or null.
[[nodiscard]] const InteractionContact* FindContact(const InteractionRole& role, std::string_view contactId) noexcept;
/// The leader's role (the named one, or the first).
[[nodiscard]] const InteractionRole& LeaderOf(const InteractionSet& set) noexcept;

} // namespace AE::PoseDrive
