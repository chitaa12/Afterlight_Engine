// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "posedrive_interaction_document.h"
#include "posedrive_takedown_document.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <utility>

namespace AE::PoseDrive {
namespace {

constexpr std::size_t kMaximumUndoSteps = 200U;

[[nodiscard]] DocumentResult Fail(const DocumentCode code, std::string message) {
    return DocumentResult{code, std::move(message)};
}

[[nodiscard]] std::string Number(const double value) {
    char text[32];
    std::snprintf(text, sizeof(text), "%.4g", value);
    return text;
}

[[nodiscard]] std::string Range(const TraversalCondition& condition) {
    if (condition.hasMin && condition.hasMax) {
        return Number(condition.min) + " to " + Number(condition.max);
    }
    return condition.hasMin ? "at least " + Number(condition.min) : "at most " + Number(condition.max);
}

[[nodiscard]] std::string OutOfRange(const std::size_t index, const std::size_t size, const char* what) {
    return std::string{"there is no "} + what + " " + std::to_string(index) + " (" + std::to_string(size) + " in all)";
}

[[nodiscard]] InteractionSet Starter(const std::string& id) {
    InteractionSet set;
    set.id = id;
    set.leader = "leader";
    set.roles = {InteractionRole{"leader", "interaction_leader", PlanarPose{}, {}}, InteractionRole{"partner", "interaction_partner", PlanarPose{}, {}}};
    TraversalCondition near;
    near.name = "partner.distance";
    near.hasMin = near.hasMax = true;
    near.min = 0.0;
    near.max = 2.0;
    set.start = {near};
    return set;
}

} // namespace

bool CreateStarterInteractionSet(const DocumentIo& io, const std::filesystem::path& path) {
    const InteractionSet set = Starter(PathToUtf8(path.stem()));
    return io.write && ValidateInteractionSet(set).empty() && io.write(PathToUtf8(path), kPoseInteractionKind, WriteInteractionSetJson(set));
}

DocumentResult ExportLegacyInteractionCopy(const DocumentIo& io, const std::filesystem::path& source,
                                           const std::function<bool(const std::string&)>& interactionIdInUse,
                                           std::filesystem::path* const createdPath) {
    if (createdPath != nullptr) {
        createdPath->clear();
    }
    namespace fs = std::filesystem;
    if (!source.is_absolute() || source.extension() != ".asset" || !io.read) {
        return Fail(DocumentCode::CannotRead, "Choose a saved legacy .asset to export.");
    }
    if (!interactionIdInUse || !io.write) {
        return Fail(DocumentCode::CannotWrite, "Interaction asset services are unavailable.");
    }
    const auto legacy = io.read(PathToUtf8(source), kPoseTakedownKind);
    if (!legacy) {
        return Fail(DocumentCode::CannotRead, "Could not read the saved legacy asset.");
    }
    InteractionVariants asset;
    if (const auto result = ImportLegacyDirectedInteraction(*legacy, asset); !result.IsValid()) {
        return Fail(DocumentCode::InvalidSchema,
                    result.field.empty() ? result.message : result.field + ": " + result.message);
    }
    if (interactionIdInUse(asset.id)) {
        return Fail(DocumentCode::CannotWrite, "An Interaction already uses the ID \"" + asset.id + "\".");
    }
    const std::string payload = WriteInteractionVariantsJson(asset);
    if (payload.empty()) {
        return Fail(DocumentCode::InvalidSchema, "Could not encode the converted Interaction.");
    }

    const fs::path parent = source.parent_path();
    const fs::path destination = parent / PathFromUtf8(PathToUtf8(source.stem()) + ".interaction.asset");
    std::error_code ec;
    fs::path staging;
    for (int i = 0; i < 32; ++i) {
        const fs::path candidate = parent / (".posedrive-export-" + std::to_string(i));
        if (fs::create_directory(candidate, ec)) {
            staging = candidate;
            break;
        }
        if (ec && ec != std::errc::file_exists) {
            break;
        }
    }
    if (staging.empty()) {
        return Fail(DocumentCode::CannotWrite, "Could not stage the Interaction beside the original.");
    }
    const fs::path staged = staging / "staged.asset";
    struct Cleanup final {
        const fs::path& path;
        const fs::path& folder;
        ~Cleanup() {
            std::error_code ignored;
            fs::remove(path, ignored);
            fs::remove(folder, ignored);
        }
    } cleanup{staged, staging};

    if (!io.write(PathToUtf8(staged), kPoseInteractionKind, payload) ||
        io.read(PathToUtf8(staged), kPoseInteractionKind) != std::optional<std::string>{payload}) {
        return Fail(DocumentCode::CannotWrite, "Could not write and verify the typed Interaction copy.");
    }
    // WriteAssetFile replaces files. Publish only the completed file, using a filesystem operation that never replaces
    // the destination (including a link or a file created after validation).
    fs::create_hard_link(staged, destination, ec);
    if (ec == std::errc::file_exists) {
        return Fail(DocumentCode::CannotWrite, "The Interaction copy already exists; it was not replaced.");
    }
    if (ec) {
        return Fail(DocumentCode::CannotWrite, "This folder could not publish the Interaction without replacing files.");
    }
    if (createdPath != nullptr) {
        *createdPath = destination;
    }
    return {DocumentCode::Ok, "Created " + PathToUtf8(destination.filename()) + ". The original was kept."};
}

InteractionDocument::InteractionDocument(DocumentIo io) : m_io(std::move(io)) {}

DocumentResult InteractionDocument::Open(const std::filesystem::path& path) {
    const std::optional<std::string> payload = m_io.read ? m_io.read(PathToUtf8(path), kPoseInteractionKind) : std::nullopt;
    if (!payload.has_value()) {
        return Fail(DocumentCode::CannotRead, PathToUtf8(path.filename()) + " is not a readable interaction set.");
    }
    InteractionVariants asset;
    // Keep v1 files in v1 until their runtime consumer has migrated; v2 files must retain every variant.
    const bool isV1 = ImportSingleInteraction(*payload, asset).IsValid();
    if (!isV1) {
        if (const auto parsed = ParseInteractionVariants(*payload, asset); !parsed.IsValid()) {
            return Fail(DocumentCode::CannotRead, PathToUtf8(path.filename()) + ": " +
                        (parsed.field.empty() ? parsed.message : parsed.field + ": " + parsed.message));
        }
    }
    m_open = true;
    m_versionTwo = m_savedVersionTwo = !isV1;
    m_path = path;
    m_asset = std::move(asset);
    m_saved = m_asset;
    m_selected = 0U;
    RefreshSelected();
    m_undo.clear();
    m_redo.clear();
    return {};
}

void InteractionDocument::RefreshSelected() {
    m_set = m_asset.variants[m_selected].pair;
    m_set.library = m_asset.library;
}

bool InteractionDocument::SelectVariant(const std::size_t index) {
    if (!m_open || index >= m_asset.variants.size() || index == m_selected) {
        return false;
    }
    m_selected = index;
    RefreshSelected();
    return true;
}

DocumentResult InteractionDocument::Save() {
    if (!m_open) {
        return Fail(DocumentCode::CannotWrite, "There is no interaction set open.");
    }
    if (const std::string problem = ValidateInteractionVariants(m_asset); !problem.empty()) {
        return Fail(DocumentCode::InvalidSchema, "The set is not valid, so it is not saved: " + problem);
    }
    const std::string payload = m_versionTwo ? WriteInteractionVariantsJson(m_asset) : WriteInteractionSetJson(m_set);
    if (payload.empty() || !m_io.write || !m_io.write(PathToUtf8(m_path), kPoseInteractionKind, payload)) {
        return Fail(DocumentCode::CannotWrite, "Could not write " + PathToUtf8(m_path.filename()) + ".");
    }
    m_saved = m_asset;
    m_savedVersionTwo = m_versionTwo;
    return {};
}

std::string InteractionDocument::Apply(const std::function<std::string(InteractionSet&)>& edit) {
    return ApplyVariant([&](InteractionVariant& variant) { return edit(variant.pair); });
}

std::string InteractionDocument::ApplyVariant(const std::function<std::string(InteractionVariant&)>& edit) {
    if (!m_open) {
        return "There is no interaction set open.";
    }
    InteractionVariants copy = m_asset;
    InteractionVariant& variant = copy.variants[m_selected];
    variant.pair.library = m_asset.library;
    if (std::string problem = edit(variant); !problem.empty()) {
        return problem;
    }
    if (!m_versionTwo) {
        copy.id = variant.pair.id;
    }
    copy.library = std::move(variant.pair.library);
    variant.pair.library.clear();
    return CommitVariantEdit(std::move(copy), m_selected, m_versionTwo);
}

std::string InteractionDocument::CommitVariantEdit(InteractionVariants copy, const std::size_t selected, const bool versionTwo) {
    if (copy == m_asset && versionTwo == m_versionTwo) {
        return {};
    }
    if (std::string problem = ValidateInteractionVariants(copy); !problem.empty()) {
        return problem;
    }
    m_undo.push_back({std::move(m_asset), m_selected, m_versionTwo});
    if (m_undo.size() > kMaximumUndoSteps) {
        m_undo.erase(m_undo.begin());
    }
    m_asset = std::move(copy);
    m_selected = selected;
    m_versionTwo = versionTwo;
    RefreshSelected();
    m_redo.clear();
    return {};
}

bool InteractionDocument::Undo() {
    if (m_undo.empty()) {
        return false;
    }
    m_redo.push_back({std::move(m_asset), m_selected, m_versionTwo});
    m_asset = std::move(m_undo.back().asset);
    m_selected = m_undo.back().selected;
    m_versionTwo = m_undo.back().versionTwo;
    m_undo.pop_back();
    RefreshSelected();
    return true;
}

bool InteractionDocument::Redo() {
    if (m_redo.empty()) {
        return false;
    }
    m_undo.push_back({std::move(m_asset), m_selected, m_versionTwo});
    m_asset = std::move(m_redo.back().asset);
    m_selected = m_redo.back().selected;
    m_versionTwo = m_redo.back().versionTwo;
    m_redo.pop_back();
    RefreshSelected();
    return true;
}

std::string InteractionDocument::SetId(const std::string& id) {
    return Apply([&](InteractionSet& set) -> std::string {
        set.id = id;
        return {};
    });
}

std::string InteractionDocument::SetLibrary(const std::string& path) {
    return Apply([&](InteractionSet& set) -> std::string {
        if (std::string problem = LibraryPathProblem(path); !problem.empty()) {
            return problem;
        }
        set.library = path;
        return {};
    });
}

std::string InteractionDocument::AddDirectedVariant(const std::string& id) {
    if (!m_open) {
        return "There is no interaction set open.";
    }
    if (m_set.roles.size() != 2U) {
        return "A directed variant needs exactly two roles.";
    }
    InteractionVariants copy = m_asset;
    InteractionVariant added = copy.variants[m_selected];
    added.pair.id = id;
    if (!added.directed) {
        DirectedInteractionProfile profile;
        profile.initiator = LeaderOf(added.pair).id;
        profile.recipient = added.pair.roles[0].id == profile.initiator ? added.pair.roles[1].id : added.pair.roles[0].id;
        added.pair.leader = profile.initiator;
        added.directed = std::move(profile);
    }
    const std::size_t selected = copy.variants.size();
    copy.variants.push_back(std::move(added));
    return CommitVariantEdit(std::move(copy), selected, true);
}

std::string InteractionDocument::SetDirectedApproach(const std::string& initiator, const std::string& recipient,
                                                       const InteractionAnchor anchor, const float distanceTolerance,
                                                       const float angleTolerance) {
    return ApplyVariant([&](InteractionVariant& variant) -> std::string {
        if (!variant.directed) {
            return "The selected variant is not directed.";
        }
        if (initiator == recipient || FindRole(variant.pair, initiator) == nullptr ||
            FindRole(variant.pair, recipient) == nullptr) {
            return "Choose two different roles for the directed variant.";
        }
        variant.directed->initiator = initiator;
        variant.directed->recipient = recipient;
        variant.directed->anchor = anchor;
        variant.directed->approachDistanceTolerance = distanceTolerance;
        variant.directed->approachAngleTolerance = angleTolerance;
        variant.pair.leader = initiator;
        return {};
    });
}

std::string InteractionDocument::SetDirectedExit(const DirectedExitPhase phase, const DirectedParticipant participant,
                                                   const InteractionExit& value) {
    return ApplyVariant([&](InteractionVariant& variant) -> std::string {
        if (!variant.directed) {
            return "The selected variant is not directed.";
        }
        if ((phase != DirectedExitPhase::Completed && phase != DirectedExitPhase::Interrupted) ||
            (participant != DirectedParticipant::Initiator && participant != DirectedParticipant::Recipient)) {
            return "Choose a directed exit slot.";
        }
        auto& exits = phase == DirectedExitPhase::Completed ? variant.directed->completed : variant.directed->interrupted;
        auto& exit = participant == DirectedParticipant::Initiator ? exits.initiator : exits.recipient;
        exit = value;
        return {};
    });
}

std::string InteractionDocument::SetLeader(const std::string& roleId) {
    return ApplyVariant([&](InteractionVariant& variant) -> std::string {
        if (variant.directed && variant.directed->initiator != roleId) {
            return "Use Directed Setup to change which role initiates this variant.";
        }
        variant.pair.leader = roleId;
        return {};
    });
}

std::string InteractionDocument::AddRole(const std::string& id) {
    return Apply([&](InteractionSet& set) -> std::string {
        if (std::ranges::any_of(set.roles, [&](const InteractionRole& r) { return r.id == id; })) {
            return "the role \"" + id + "\" exists already";
        }
        set.roles.push_back(InteractionRole{id, "interaction_" + id, PlanarPose{}, {}});
        return {};
    });
}

std::string InteractionDocument::RemoveRole(const std::size_t role) {
    return Apply([&](InteractionSet& set) -> std::string {
        if (role >= set.roles.size()) {
            return OutOfRange(role, set.roles.size(), "role");
        }
        if (set.roles.size() <= kMinimumInteractionRoles) {
            return "an interaction needs at least " + std::to_string(kMinimumInteractionRoles) + " roles";
        }
        const std::string id = set.roles[role].id;
        std::erase_if(set.links, [&](const ContactLink& l) { return l.fromRole == id || l.toRole == id; });
        set.roles.erase(set.roles.begin() + static_cast<std::ptrdiff_t>(role));
        if (set.leader == id) {
            set.leader.clear();
        }
        return {};
    });
}

std::string InteractionDocument::RenameRole(const std::size_t role, const std::string& id) {
    return ApplyVariant([&](InteractionVariant& variant) -> std::string {
        InteractionSet& set = variant.pair;
        if (role >= set.roles.size()) {
            return OutOfRange(role, set.roles.size(), "role");
        }
        for (std::size_t other = 0U; other < set.roles.size(); ++other) {
            if (other != role && set.roles[other].id == id) {
                return "the role \"" + id + "\" exists already";
            }
        }
        const std::string old = set.roles[role].id;
        set.roles[role].id = id;
        for (ContactLink& link : set.links) {
            if (link.fromRole == old) {
                link.fromRole = id;
            }
            if (link.toRole == old) {
                link.toRole = id;
            }
        }
        if (set.leader == old) {
            set.leader = id;
        }
        if (variant.directed) {
            if (variant.directed->initiator == old) {
                variant.directed->initiator = id;
            }
            if (variant.directed->recipient == old) {
                variant.directed->recipient = id;
            }
        }
        return {};
    });
}

std::string InteractionDocument::SetRoleClip(const std::size_t role, const std::string& clip) {
    return Apply([&](InteractionSet& set) -> std::string {
        if (role >= set.roles.size()) {
            return OutOfRange(role, set.roles.size(), "role");
        }
        set.roles[role].clip = clip;
        return {};
    });
}

std::string InteractionDocument::SetRoleAnchor(const std::size_t role, const PlanarPose& anchor) {
    return Apply([&](InteractionSet& set) -> std::string {
        if (role >= set.roles.size()) {
            return OutOfRange(role, set.roles.size(), "role");
        }
        set.roles[role].anchor = anchor;
        return {};
    });
}

std::string InteractionDocument::AddContact(const std::size_t role, const InteractionContact& contact) {
    return Apply([&](InteractionSet& set) -> std::string {
        if (role >= set.roles.size()) {
            return OutOfRange(role, set.roles.size(), "role");
        }
        set.roles[role].contacts.push_back(contact);
        return {};
    });
}

std::string InteractionDocument::SetContact(const std::size_t role, const std::size_t contact, const InteractionContact& value) {
    return Apply([&](InteractionSet& set) -> std::string {
        if (role >= set.roles.size()) {
            return OutOfRange(role, set.roles.size(), "role");
        }
        auto& contacts = set.roles[role].contacts;
        if (contact >= contacts.size()) {
            return OutOfRange(contact, contacts.size(), "contact");
        }
        const std::string old = contacts[contact].id;
        const std::string& roleId = set.roles[role].id;
        contacts[contact] = value;
        if (old != value.id) {
            for (ContactLink& link : set.links) {
                if (link.fromRole == roleId && link.fromContact == old) {
                    link.fromContact = value.id;
                }
                if (link.toRole == roleId && link.toContact == old) {
                    link.toContact = value.id;
                }
            }
        }
        return {};
    });
}

std::string InteractionDocument::RemoveContact(const std::size_t role, const std::size_t contact) {
    return Apply([&](InteractionSet& set) -> std::string {
        if (role >= set.roles.size()) {
            return OutOfRange(role, set.roles.size(), "role");
        }
        auto& contacts = set.roles[role].contacts;
        if (contact >= contacts.size()) {
            return OutOfRange(contact, contacts.size(), "contact");
        }
        const std::string roleId = set.roles[role].id;
        const std::string id = contacts[contact].id;
        std::erase_if(set.links, [&](const ContactLink& l) {
            return (l.fromRole == roleId && l.fromContact == id) || (l.toRole == roleId && l.toContact == id);
        });
        contacts.erase(contacts.begin() + static_cast<std::ptrdiff_t>(contact));
        return {};
    });
}

std::string InteractionDocument::AddLink(const ContactLink& link) {
    return Apply([&](InteractionSet& set) -> std::string {
        set.links.push_back(link);
        return {};
    });
}

std::string InteractionDocument::SetLink(const std::size_t link, const ContactLink& value) {
    return Apply([&](InteractionSet& set) -> std::string {
        if (link >= set.links.size()) {
            return OutOfRange(link, set.links.size(), "link");
        }
        set.links[link] = value;
        return {};
    });
}

std::string InteractionDocument::RemoveLink(const std::size_t link) {
    return Apply([&](InteractionSet& set) -> std::string {
        if (link >= set.links.size()) {
            return OutOfRange(link, set.links.size(), "link");
        }
        set.links.erase(set.links.begin() + static_cast<std::ptrdiff_t>(link));
        return {};
    });
}

std::string InteractionDocument::AddStartCondition(const TraversalCondition& condition) {
    return Apply([&](InteractionSet& set) -> std::string {
        set.start.push_back(condition);
        return {};
    });
}

std::string InteractionDocument::SetStartCondition(const std::size_t condition, const TraversalCondition& value) {
    return Apply([&](InteractionSet& set) -> std::string {
        if (condition >= set.start.size()) {
            return OutOfRange(condition, set.start.size(), "condition");
        }
        set.start[condition] = value;
        return {};
    });
}

std::string InteractionDocument::RemoveStartCondition(const std::size_t condition) {
    return Apply([&](InteractionSet& set) -> std::string {
        if (condition >= set.start.size()) {
            return OutOfRange(condition, set.start.size(), "condition");
        }
        set.start.erase(set.start.begin() + static_cast<std::ptrdiff_t>(condition));
        return {};
    });
}

std::string InteractionDocument::SetCorrection(const float from, const float to) {
    return Apply([&](InteractionSet& set) -> std::string {
        set.correction.from = from;
        set.correction.to = to;
        return {};
    });
}

std::vector<InteractionProblem> InteractionDocument::Problems(const std::function<bool(const std::string& clip)>& clipExists) const {
    std::vector<InteractionProblem> problems;
    if (!m_open) {
        return problems;
    }
    if (const std::string invalid = ValidateInteractionSet(m_set); !invalid.empty()) {
        problems.push_back(InteractionProblem{InteractionProblem::Kind::Invalid, -1, invalid});
        return problems;   // the rest only makes sense for a set that can be used
    }
    const InteractionRole& leader = LeaderOf(m_set);
    for (std::size_t r = 0U; r < m_set.roles.size(); ++r) {
        const InteractionRole& role = m_set.roles[r];
        if (clipExists && !clipExists(role.clip)) {
            problems.push_back(InteractionProblem{InteractionProblem::Kind::ClipMissing, static_cast<int>(r),
                                                  "the clip of " + role.id + " \"" + role.clip + "\" is not in the animation library"});
        }
        if (role.id == leader.id) {
            continue;
        }
        const bool linked = std::ranges::any_of(m_set.links, [&](const ContactLink& l) {
            return (l.fromRole == role.id && l.toRole == leader.id) || (l.toRole == role.id && l.fromRole == leader.id);
        });
        if (!linked) {
            problems.push_back(InteractionProblem{InteractionProblem::Kind::Unlinked, static_cast<int>(r),
                                                  role.id + " has no link to the leader " + leader.id + ", so it is only put by its anchor and never brought to the leader's contacts"});
        }
    }
    return problems;
}

std::optional<PlanarPose> InteractionTestPreviewPose(const InteractionSet& set, const std::string_view role,
                                                    const PlanarPose& leader, const PlanarPose& partner) {
    if (set.roles.size() != 2U || FindRole(set, role) == nullptr) {
        return std::nullopt;
    }
    return role == LeaderOf(set).id ? leader : partner;
}

InteractionTestResult InteractionDocument::Test(const PlanarPose& leader, const PlanarPose& partner, const TraversalNumberFn& graphNumbers) const {
    InteractionTestResult result;
    if (!m_open) {
        return result;
    }
    if (m_set.roles.size() != 2U) {
        result.problem = "The search plays pairs: a set with " + std::to_string(m_set.roles.size()) + " roles is never matched.";
        return result;
    }
    const auto set = std::make_shared<const InteractionSet>(m_set);
    const std::shared_ptr<const InteractionSet> sets[] = {set};
    const PairSearch search = SearchPair(sets, leader, partner, false, graphNumbers);
    if (!search.problem.empty()) {
        result.problem = search.problem;
        return result;
    }
    const PartnerNumbers measured = MeasurePartner(leader, partner);
    for (const TraversalCondition& condition : m_set.start) {
        double value = 0.0;
        const bool known = IsPartnerName(condition.name) ? PartnerNumber(measured, condition.name, value) : (graphNumbers && graphNumbers(condition.name, value));
        if (!known) {
            result.reason = "no value for " + condition.name;
            break;
        }
        if (!std::isfinite(value) || (condition.hasMin && value < condition.min) || (condition.hasMax && value > condition.max)) {
            result.reason = condition.name + " is " + Number(value) + ", needs " + Range(condition);
            break;
        }
    }
    if (search.candidates.empty()) {
        return result;
    }
    result.fits = true;
    result.reason.clear();
    result.margin = search.candidates.front().margin;
    // Where each clip would be put: both anchors land on the one in the middle of the two.
    const InteractionRole& leading = LeaderOf(m_set);
    std::vector<GroupMember> members;
    for (const InteractionRole& role : m_set.roles) {
        members.push_back(GroupMember{role.id, role.id == leading.id ? "leader" : "partner", 1.0});
    }
    const PairGroup::Started started = PairGroup::Start(set, members, AnchorBetween(leader, partner), 0.0);
    if (started.group) {
        result.placed = true;
        result.anchor = started.group->WorldAnchor();
        for (const InteractionRole& role : m_set.roles) {
            result.places.push_back(started.group->BasePlacement(role.id));
            result.residuals.push_back(started.group->Residual(role.id));
        }
    }
    return result;
}

} // namespace AE::PoseDrive
