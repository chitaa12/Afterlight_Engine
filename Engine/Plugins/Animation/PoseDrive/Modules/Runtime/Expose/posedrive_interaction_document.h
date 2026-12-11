// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include "posedrive_document.h"
#include "posedrive_interaction_search.h"
#include "posedrive_interaction_variants.h"
#include "posedrive_pair_group.h"

#include <cstddef>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace AE::PoseDrive {

// The interaction set as the editor edits it, with no user interface in it: the open `.aeinteraction`, every edit as one
// undo step applied to a copy and checked before it is kept, the problems of the set (against the clips of an animation
// library when one is given) and a test that says whether the set fits two characters standing where they are, why not,
// and where each role's clip would be put.

/// The asset kind of a `.aeinteraction` file (the engine's `.ae*` envelope kinds, ae_assets.h).
inline constexpr std::uint32_t kPoseInteractionKind = 24U;

/// A new, valid `.aeinteraction` at `path`: the id taken from the file name, a leader and a partner role (clips named
/// `interaction_leader` and `interaction_partner`, to be replaced by the author's own) and the partner within two metres.
[[nodiscard]] bool CreateStarterInteractionSet(const DocumentIo& io, const std::filesystem::path& path);

/// Explicitly export a saved legacy set as a sibling typed Interaction asset. Never writes the source or replaces a
/// destination. The caller supplies the current project Interaction ID lookup to prevent hiding an existing asset.
[[nodiscard]] DocumentResult ExportLegacyInteractionCopy(
    const DocumentIo& io, const std::filesystem::path& source,
    const std::function<bool(const std::string&)>& interactionIdInUse, std::filesystem::path* createdPath = nullptr);

/// One thing wrong or worth knowing about the set.
struct InteractionProblem final {
    enum class Kind : std::uint8_t { Invalid, ClipMissing, Unlinked };
    Kind kind = Kind::Invalid;
    /// The role it is about, or -1.
    int role = -1;
    std::string text;
};

/// What the numbers say about the set.
struct InteractionTestResult final {
    bool fits = false;
    /// How comfortably it fits (see `PairCandidate`); 0 when it does not.
    double margin = 0.0;
    /// When it does not fit: the first start condition that fails, in words ("partner.distance is 4.2, needs 0 to 2").
    std::string reason;
    /// Set when a pose is not finite, or the set has more than two roles (the search plays pairs).
    std::string problem;
    /// When it fits and starts: the world anchor and, per role (in the set's order), where the root of its clip would be
    /// put and how far the linked contacts are still apart once the correction is all applied.
    bool placed = false;
    PlanarPose anchor;
    std::vector<PlanarPose> places;
    std::vector<float> residuals;
};

/// The two test pins are independent of the authored match anchors and contact correction.
[[nodiscard]] std::optional<PlanarPose> InteractionTestPreviewPose(const InteractionSet& set, std::string_view role,
                                                                  const PlanarPose& leader, const PlanarPose& partner);

enum class DirectedExitPhase : std::uint8_t { Completed, Interrupted };
enum class DirectedParticipant : std::uint8_t { Initiator, Recipient };

class InteractionDocument final {
public:
    explicit InteractionDocument(DocumentIo io);

    [[nodiscard]] DocumentResult Open(const std::filesystem::path& path);
    [[nodiscard]] DocumentResult Save();
    [[nodiscard]] bool IsOpen() const noexcept {
        return m_open;
    }
    [[nodiscard]] bool IsDirty() const noexcept {
        return m_open && (m_asset != m_saved || m_versionTwo != m_savedVersionTwo);
    }
    [[nodiscard]] const std::filesystem::path& Path() const noexcept {
        return m_path;
    }
    [[nodiscard]] const InteractionSet& Set() const noexcept {
        return m_set;
    }

    [[nodiscard]] const InteractionVariants& Variants() const noexcept { return m_asset; }
    [[nodiscard]] std::size_t SelectedVariant() const noexcept { return m_selected; }
    /// Changes what is edited, not the asset or its undo history.
    [[nodiscard]] bool SelectVariant(std::size_t index);

    /// Creates a directed copy of the selected two-role variant, retaining the source variant. This explicitly upgrades
    /// v1 on save; undo preserves the old format until the creation is redone.
    [[nodiscard]] std::string AddDirectedVariant(const std::string& id);

    /// Changes the selected directed variant's roles and approach settings without changing either exit profile.
    [[nodiscard]] std::string SetDirectedApproach(const std::string& initiator, const std::string& recipient,
                                                   InteractionAnchor anchor, float distanceTolerance, float angleTolerance);

    /// Changes one participant's exit in the selected directed variant.
    [[nodiscard]] std::string SetDirectedExit(DirectedExitPhase phase, DirectedParticipant participant,
                                               const InteractionExit& value);

    // Edits. Each is one undo step and returns the reason it was refused (the set is then unchanged), or empty.
    [[nodiscard]] std::string SetId(const std::string& id);
    /// The role that starts it; empty: the first.
    /// The animation library the roles' clips are in (a project path; empty for none). Refused when `LibraryPathProblem` says so.
    [[nodiscard]] std::string SetLibrary(const std::string& path);
    [[nodiscard]] std::string SetLeader(const std::string& roleId);
    /// A new role at the end, playing a clip named `interaction_<id>` to be replaced.
    [[nodiscard]] std::string AddRole(const std::string& id);
    /// Refused below two roles. The links of the role go with it; the leader falls back to the first role.
    [[nodiscard]] std::string RemoveRole(std::size_t role);
    /// The links and the leader follow the new id.
    [[nodiscard]] std::string RenameRole(std::size_t role, const std::string& id);
    [[nodiscard]] std::string SetRoleClip(std::size_t role, const std::string& clip);
    [[nodiscard]] std::string SetRoleAnchor(std::size_t role, const PlanarPose& anchor);
    [[nodiscard]] std::string AddContact(std::size_t role, const InteractionContact& contact);
    /// The links that name the contact follow its new id.
    [[nodiscard]] std::string SetContact(std::size_t role, std::size_t contact, const InteractionContact& value);
    /// The links that name the contact go with it.
    [[nodiscard]] std::string RemoveContact(std::size_t role, std::size_t contact);
    [[nodiscard]] std::string AddLink(const ContactLink& link);
    [[nodiscard]] std::string SetLink(std::size_t link, const ContactLink& value);
    [[nodiscard]] std::string RemoveLink(std::size_t link);
    [[nodiscard]] std::string AddStartCondition(const TraversalCondition& condition);
    [[nodiscard]] std::string SetStartCondition(std::size_t condition, const TraversalCondition& value);
    /// A set with none fits wherever the characters stand.
    [[nodiscard]] std::string RemoveStartCondition(std::size_t condition);
    [[nodiscard]] std::string SetCorrection(float from, float to);

    [[nodiscard]] bool CanUndo() const noexcept {
        return !m_undo.empty();
    }
    [[nodiscard]] bool CanRedo() const noexcept {
        return !m_redo.empty();
    }
    bool Undo();
    bool Redo();

    /// What is wrong with the set; with `clipExists`, the clips the roles name that the animation library does not have.
    /// A follower with no link to the leader is listed too: its contacts are never brought to the leader's.
    [[nodiscard]] std::vector<InteractionProblem> Problems(const std::function<bool(const std::string& clip)>& clipExists = {}) const;
    /// Whether the set fits a leader and a partner standing at these poses (`graphNumbers` supplies every number that is
    /// not about the partner), and where each role's clip would be put.
    [[nodiscard]] InteractionTestResult Test(const PlanarPose& leader, const PlanarPose& partner, const TraversalNumberFn& graphNumbers) const;

private:
    [[nodiscard]] std::string Apply(const std::function<std::string(InteractionSet&)>& edit);
    [[nodiscard]] std::string ApplyVariant(const std::function<std::string(InteractionVariant&)>& edit);

    DocumentIo m_io;
    bool m_open = false;
    std::filesystem::path m_path;
    struct Snapshot final {
        InteractionVariants asset;
        std::size_t selected = 0U;
        bool versionTwo = false;
    };
    [[nodiscard]] std::string CommitVariantEdit(InteractionVariants copy, std::size_t selected, bool versionTwo);
    void RefreshSelected();

    // The existing editor works on one complete pair at a time. Its library path is projected from the shared asset.
    InteractionSet m_set;
    InteractionVariants m_asset;
    InteractionVariants m_saved;
    std::vector<Snapshot> m_undo;
    std::vector<Snapshot> m_redo;
    std::size_t m_selected = 0U;
    bool m_versionTwo = false;
    bool m_savedVersionTwo = false;
};

} // namespace AE::PoseDrive
