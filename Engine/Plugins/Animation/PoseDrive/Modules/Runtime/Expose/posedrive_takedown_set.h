// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include "posedrive_interaction_set.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace AE::PoseDrive {

// A takedown set is what one character does to another that cannot answer, as data. It is a table of rows; a row is a
// pair (the interaction set of two roles: the one that acts and the one acted on, each with a clip, an anchor and
// contacts) whose start conditions are ranges of the numbers about the partner (`partner.bearing`, `partner.facing`,
// `partner.distance`, `partner.height`), so which row fits from the front, the back or the side is the author's choice of
// ranges and never a name in code. Each row also says where its anchor is put, how close the characters have to be to
// it to start, and what each character does when the clip ends and when it is interrupted: let go back to the graph, hand
// over to the host's ragdoll with a push, or play another clip. The file is `.asset`.

inline constexpr std::uint32_t kTakedownSchemaVersion = 1U;
inline constexpr std::size_t kMaximumTakedownRows = 64U;
inline constexpr std::size_t kMaximumTakedownFileBytes = 1024U * 1024U;

/// Where the pair's anchor is put in the world.
enum class AnchorSide : std::uint8_t {
    /// Between the two characters (`AnchorBetween`).
    Between,
    /// On the character that acts: the one acted on is brought to it.
    Attacker,
    /// On the character acted on: the one that acts is brought to it.
    Victim,
};

enum class HandoffKind : std::uint8_t {
    /// The character goes back to what the graph plays, blending over `blend`.
    Release,
    /// The host's ragdoll takes the character over, started with `impulse`.
    Ragdoll,
    /// Another clip (`clip`) plays on the character, blended in over `blend`.
    Clip,
};

/// What happens to one character at an end.
struct Handoff final {
    HandoffKind kind = HandoffKind::Release;
    /// The clip played when `kind` is `Clip`; empty otherwise.
    std::string clip;
    /// Seconds to blend (0 to 10).
    float blend = 0.25F;
    /// The push the ragdoll starts with, metres per second in the character's own frame (x to its right, z ahead); only
    /// for `Ragdoll`.
    Math::Vector3 impulse;
    [[nodiscard]] bool operator==(const Handoff&) const noexcept = default;
};

/// What happens to each of the two characters.
struct HandoffPair final {
    Handoff attacker;
    Handoff victim;
    [[nodiscard]] bool operator==(const HandoffPair&) const noexcept = default;
};

struct TakedownRow final {
    std::string id;
    /// The role of the pair that acts (it leads) and the one acted on.
    std::string attacker;
    std::string victim;
    /// Roles, links, start conditions and correction window; its id is the row's.
    InteractionSet pair;
    AnchorSide anchor = AnchorSide::Between;
    /// How far each character may stand from where the clip wants it (metres on the ground, radians) for the row to
    /// start at once.
    float toleranceGround = 0.35F;
    float toleranceTurn = 0.6F;
    /// When every clip has played.
    HandoffPair exit;
    /// When the pair is interrupted.
    HandoffPair interrupted;
    [[nodiscard]] bool operator==(const TakedownRow&) const noexcept = default;
};

struct TakedownSet final {
    std::string id;
    /// The animation library (a project path such as "Animations/moves.asset") whose clips the roles name; empty
    /// when none is chosen yet. Everything that plays the set finds its clips there, so a node or a command needs
    /// only the set.
    std::string library;
    std::vector<TakedownRow> rows;
    [[nodiscard]] bool operator==(const TakedownSet&) const noexcept = default;
};

/// Why the set cannot be used (empty: it can): ids, a library path that `LibraryPathProblem` accepts, 1 to 64 rows with distinct ids, a row whose pair is two roles that
/// are the attacker and the victim (distinct) and a valid interaction set under the row's id with the attacker leading, a
/// tolerance above 0, a handoff with a clip exactly when it plays one, a finite push.
[[nodiscard]] std::string ValidateTakedownSet(const TakedownSet& set);

/// Strict: unknown fields, wrong types and everything `ValidateTakedownSet` refuses are errors; the field path names the
/// place (`rows[0].pair.roles[1].anchor.position`).
[[nodiscard]] InteractionResult ParseTakedownSet(std::string_view jsonText, TakedownSet& out);
/// The JSON `ParseTakedownSet` reads back (the set must be valid).
[[nodiscard]] std::string WriteTakedownSetJson(const TakedownSet& set);

/// The row of that id, or null.
[[nodiscard]] const TakedownRow* FindRow(const TakedownSet& set, std::string_view rowId) noexcept;

/// Takedown sets by id. Thread-safe; entries are shared, so a search holding one is not disturbed by a replacement.
class TakedownLibrary final {
public:
    /// Adds or replaces the set under its own id after `ValidateTakedownSet`; the problem, or empty.
    [[nodiscard]] std::string Set(const TakedownSet& set);
    bool Remove(const std::string& id);
    [[nodiscard]] std::shared_ptr<const TakedownSet> Find(const std::string& id) const;
    /// Every set, ordered by id.
    [[nodiscard]] std::vector<std::shared_ptr<const TakedownSet>> All() const;
    [[nodiscard]] std::size_t Count() const;

private:
    mutable std::mutex m_mutex;
    std::unordered_map<std::string, std::shared_ptr<const TakedownSet>> m_sets;
};

} // namespace AE::PoseDrive
