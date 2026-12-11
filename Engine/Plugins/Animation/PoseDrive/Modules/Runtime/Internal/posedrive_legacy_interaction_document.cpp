// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "posedrive_takedown_document.h"

#include "posedrive_interaction_search.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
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

/// A row to start from: two roles, the victim within two and a half metres, both let go at the end.
[[nodiscard]] TakedownRow StarterRow(const std::string& id) {
    TakedownRow row;
    row.id = id;
    row.attacker = "actor";
    row.victim = "target";
    row.pair.id = id;
    row.pair.leader = "actor";
    row.pair.roles = {InteractionRole{"actor", "takedown_attacker", PlanarPose{}, {}}, InteractionRole{"target", "takedown_victim", PlanarPose{}, {}}};
    TraversalCondition near;
    near.name = "partner.distance";
    near.hasMin = near.hasMax = true;
    near.min = 0.0;
    near.max = 2.5;
    row.pair.start = {near};
    row.anchor = AnchorSide::Between;
    row.exit.attacker.kind = HandoffKind::Release;
    row.exit.victim.kind = HandoffKind::Release;
    row.interrupted.attacker.kind = HandoffKind::Release;
    row.interrupted.victim.kind = HandoffKind::Release;
    return row;
}

[[nodiscard]] std::string UniqueRowId(const TakedownSet& set, const std::string& stem) {
    const auto used = [&](const std::string& id) {
        return std::ranges::any_of(set.rows, [&](const TakedownRow& r) { return r.id == id; });
    };
    if (!stem.empty() && !used(stem)) {
        return stem;
    }
    const std::string base = stem.empty() ? "row" : stem;
    for (std::size_t n = 2U;; ++n) {
        std::string candidate = base + "_" + std::to_string(n);
        if (!used(candidate)) {
            return candidate;
        }
    }
}

[[nodiscard]] InteractionRole* RoleOf(TakedownRow& row, const TakedownWho who) {
    const std::string& id = who == TakedownWho::Attacker ? row.attacker : row.victim;
    for (InteractionRole& role : row.pair.roles) {
        if (role.id == id) {
            return &role;
        }
    }
    return nullptr;
}

} // namespace

bool CreateStarterTakedownSet(const DocumentIo& io, const std::filesystem::path& path) {
    TakedownSet set;
    set.id = PathToUtf8(path.stem());
    set.rows = {StarterRow("front")};
    return io.write && ValidateTakedownSet(set).empty() && io.write(PathToUtf8(path), kPoseTakedownKind, WriteTakedownSetJson(set));
}

TakedownDocument::TakedownDocument(DocumentIo io) : m_io(std::move(io)) {}

DocumentResult TakedownDocument::Open(const std::filesystem::path& path) {
    const std::optional<std::string> payload = m_io.read ? m_io.read(PathToUtf8(path), kPoseTakedownKind) : std::nullopt;
    TakedownSet set;
    if (!payload.has_value()) {
        return Fail(DocumentCode::CannotRead, PathToUtf8(path.filename()) + " is not a readable Interaction set.");
    }
    if (const InteractionResult parsed = ParseTakedownSet(*payload, set); !parsed.IsValid()) {
        return Fail(DocumentCode::CannotRead, PathToUtf8(path.filename()) + ": " + (parsed.field.empty() ? parsed.message : parsed.field + ": " + parsed.message));
    }
    m_open = true;
    m_path = path;
    m_set = set;
    m_saved = std::move(set);
    m_undo.clear();
    m_redo.clear();
    return {};
}

DocumentResult TakedownDocument::Save() {
    if (!m_open) {
        return Fail(DocumentCode::CannotWrite, "There is no Interaction set open.");
    }
    if (const std::string problem = ValidateTakedownSet(m_set); !problem.empty()) {
        return Fail(DocumentCode::InvalidSchema, "The set is not valid, so it is not saved: " + problem);
    }
    if (!m_io.write || !m_io.write(PathToUtf8(m_path), kPoseTakedownKind, WriteTakedownSetJson(m_set))) {
        return Fail(DocumentCode::CannotWrite, "Could not write " + PathToUtf8(m_path.filename()) + ".");
    }
    m_saved = m_set;
    return {};
}

std::string TakedownDocument::Apply(const std::function<std::string(TakedownSet&)>& edit) {
    if (!m_open) {
        return "There is no Interaction set open.";
    }
    TakedownSet copy = m_set;
    if (std::string problem = edit(copy); !problem.empty()) {
        return problem;
    }
    if (std::string problem = ValidateTakedownSet(copy); !problem.empty()) {
        return problem;
    }
    if (copy == m_set) {
        return {};
    }
    m_undo.push_back(std::move(m_set));
    if (m_undo.size() > kMaximumUndoSteps) {
        m_undo.erase(m_undo.begin());
    }
    m_set = std::move(copy);
    m_redo.clear();
    return {};
}

bool TakedownDocument::Undo() {
    if (m_undo.empty()) {
        return false;
    }
    m_redo.push_back(std::move(m_set));
    m_set = std::move(m_undo.back());
    m_undo.pop_back();
    return true;
}

bool TakedownDocument::Redo() {
    if (m_redo.empty()) {
        return false;
    }
    m_undo.push_back(std::move(m_set));
    m_set = std::move(m_redo.back());
    m_redo.pop_back();
    return true;
}

std::string TakedownDocument::SetId(const std::string& id) {
    return Apply([&](TakedownSet& set) -> std::string {
        set.id = id;
        return {};
    });
}

std::string TakedownDocument::SetLibrary(const std::string& path) {
    return Apply([&](TakedownSet& set) -> std::string {
        if (std::string problem = LibraryPathProblem(path); !problem.empty()) {
            return problem;
        }
        set.library = path;
        return {};
    });
}

std::string TakedownDocument::AddRow(const int after, const std::string& id) {
    return Apply([&](TakedownSet& set) -> std::string {
        if (after < -1 || after >= static_cast<int>(set.rows.size())) {
            return OutOfRange(static_cast<std::size_t>(std::max(after, 0)), set.rows.size(), "row");
        }
        if (std::ranges::any_of(set.rows, [&](const TakedownRow& r) { return r.id == id; })) {
            return "the row \"" + id + "\" exists already";
        }
        set.rows.insert(set.rows.begin() + (after + 1), StarterRow(id));
        return {};
    });
}

std::string TakedownDocument::DuplicateRow(const std::size_t row) {
    return Apply([&](TakedownSet& set) -> std::string {
        if (row >= set.rows.size()) {
            return OutOfRange(row, set.rows.size(), "row");
        }
        TakedownRow copy = set.rows[row];
        copy.id = UniqueRowId(set, copy.id);
        copy.pair.id = copy.id;
        set.rows.insert(set.rows.begin() + static_cast<std::ptrdiff_t>(row) + 1, std::move(copy));
        return {};
    });
}

std::string TakedownDocument::RemoveRow(const std::size_t row) {
    return Apply([&](TakedownSet& set) -> std::string {
        if (row >= set.rows.size()) {
            return OutOfRange(row, set.rows.size(), "row");
        }
        if (set.rows.size() == 1U) {
            return "an interaction set needs at least one row";
        }
        set.rows.erase(set.rows.begin() + static_cast<std::ptrdiff_t>(row));
        return {};
    });
}

std::string TakedownDocument::MoveRow(const std::size_t from, const std::size_t to) {
    return Apply([&](TakedownSet& set) -> std::string {
        if (from >= set.rows.size() || to >= set.rows.size()) {
            return OutOfRange(std::max(from, to), set.rows.size(), "row");
        }
        TakedownRow moved = std::move(set.rows[from]);
        set.rows.erase(set.rows.begin() + static_cast<std::ptrdiff_t>(from));
        set.rows.insert(set.rows.begin() + static_cast<std::ptrdiff_t>(to), std::move(moved));
        return {};
    });
}

std::string TakedownDocument::RenameRow(const std::size_t row, const std::string& id) {
    return Apply([&](TakedownSet& set) -> std::string {
        if (row >= set.rows.size()) {
            return OutOfRange(row, set.rows.size(), "row");
        }
        for (std::size_t other = 0U; other < set.rows.size(); ++other) {
            if (other != row && set.rows[other].id == id) {
                return "the row \"" + id + "\" exists already";
            }
        }
        set.rows[row].id = id;
        set.rows[row].pair.id = id;
        return {};
    });
}

std::string TakedownDocument::SetAnchorSide(const std::size_t row, const AnchorSide side) {
    return Apply([&](TakedownSet& set) -> std::string {
        if (row >= set.rows.size()) {
            return OutOfRange(row, set.rows.size(), "row");
        }
        set.rows[row].anchor = side;
        return {};
    });
}

std::string TakedownDocument::SetTolerance(const std::size_t row, const float ground, const float turn) {
    return Apply([&](TakedownSet& set) -> std::string {
        if (row >= set.rows.size()) {
            return OutOfRange(row, set.rows.size(), "row");
        }
        set.rows[row].toleranceGround = ground;
        set.rows[row].toleranceTurn = turn;
        return {};
    });
}

std::string TakedownDocument::SetClip(const std::size_t row, const TakedownWho who, const std::string& clip) {
    return Apply([&](TakedownSet& set) -> std::string {
        if (row >= set.rows.size()) {
            return OutOfRange(row, set.rows.size(), "row");
        }
        InteractionRole* role = RoleOf(set.rows[row], who);
        if (role == nullptr) {
            return "the row has no such role";
        }
        role->clip = clip;
        return {};
    });
}

std::string TakedownDocument::SetRoleAnchor(const std::size_t row, const TakedownWho who, const PlanarPose& anchor) {
    return Apply([&](TakedownSet& set) -> std::string {
        if (row >= set.rows.size()) {
            return OutOfRange(row, set.rows.size(), "row");
        }
        InteractionRole* role = RoleOf(set.rows[row], who);
        if (role == nullptr) {
            return "the row has no such role";
        }
        role->anchor = anchor;
        return {};
    });
}

std::string TakedownDocument::AddStartCondition(const std::size_t row, const TraversalCondition& condition) {
    return Apply([&](TakedownSet& set) -> std::string {
        if (row >= set.rows.size()) {
            return OutOfRange(row, set.rows.size(), "row");
        }
        set.rows[row].pair.start.push_back(condition);
        return {};
    });
}

std::string TakedownDocument::SetStartCondition(const std::size_t row, const std::size_t condition, const TraversalCondition& value) {
    return Apply([&](TakedownSet& set) -> std::string {
        if (row >= set.rows.size()) {
            return OutOfRange(row, set.rows.size(), "row");
        }
        if (condition >= set.rows[row].pair.start.size()) {
            return OutOfRange(condition, set.rows[row].pair.start.size(), "condition");
        }
        set.rows[row].pair.start[condition] = value;
        return {};
    });
}

std::string TakedownDocument::RemoveStartCondition(const std::size_t row, const std::size_t condition) {
    return Apply([&](TakedownSet& set) -> std::string {
        if (row >= set.rows.size()) {
            return OutOfRange(row, set.rows.size(), "row");
        }
        auto& start = set.rows[row].pair.start;
        if (condition >= start.size()) {
            return OutOfRange(condition, start.size(), "condition");
        }
        start.erase(start.begin() + static_cast<std::ptrdiff_t>(condition));
        return {};
    });
}

std::string TakedownDocument::SetHandoff(const std::size_t row, const HandoffSlot slot, const TakedownWho who, const Handoff& handoff) {
    return Apply([&](TakedownSet& set) -> std::string {
        if (row >= set.rows.size()) {
            return OutOfRange(row, set.rows.size(), "row");
        }
        HandoffPair& pair = slot == HandoffSlot::Exit ? set.rows[row].exit : set.rows[row].interrupted;
        (who == TakedownWho::Attacker ? pair.attacker : pair.victim) = handoff;
        return {};
    });
}

std::vector<TakedownProblem> TakedownDocument::Problems(const std::function<bool(const std::string& clip)>& clipExists) const {
    std::vector<TakedownProblem> problems;
    if (!m_open) {
        return problems;
    }
    if (const std::string invalid = ValidateTakedownSet(m_set); !invalid.empty()) {
        problems.push_back(TakedownProblem{TakedownProblem::Kind::Invalid, -1, invalid});
        return problems;   // the rest only makes sense for a set that can be used
    }
    for (std::size_t r = 1U; r < m_set.rows.size(); ++r) {
        for (std::size_t earlier = 0U; earlier < r; ++earlier) {
            if (m_set.rows[r].pair.start == m_set.rows[earlier].pair.start) {
                problems.push_back(TakedownProblem{TakedownProblem::Kind::Repeated, static_cast<int>(r),
                                                   "row \"" + m_set.rows[r].id + "\" has the same start conditions as \"" + m_set.rows[earlier].id +
                                                       "\", so it is chosen only when the earlier one is not"});
                break;
            }
        }
    }
    if (clipExists) {
        for (std::size_t r = 0U; r < m_set.rows.size(); ++r) {
            const TakedownRow& row = m_set.rows[r];
            const auto check = [&](const std::string& clip, const std::string& what) {
                if (!clip.empty() && !clipExists(clip)) {
                    problems.push_back(TakedownProblem{TakedownProblem::Kind::ClipMissing, static_cast<int>(r),
                                                       "row \"" + row.id + "\": " + what + " \"" + clip + "\" is not in the animation library"});
                }
            };
            for (const InteractionRole& role : row.pair.roles) {
                check(role.clip, "the clip of " + role.id);
            }
            check(row.exit.attacker.clip, "the exit clip of the attacker");
            check(row.exit.victim.clip, "the exit clip of the victim");
            check(row.interrupted.attacker.clip, "the interrupted clip of the attacker");
            check(row.interrupted.victim.clip, "the interrupted clip of the victim");
        }
    }
    return problems;
}

TakedownTestResult TakedownDocument::Test(const PlanarPose& attacker, const PlanarPose& victim, const TraversalNumberFn& graphNumbers) const {
    TakedownTestResult result;
    if (!m_open) {
        return result;
    }
    const auto set = std::make_shared<const TakedownSet>(m_set);
    const std::shared_ptr<const TakedownSet> sets[] = {set};
    const TakedownSearch search = SearchTakedown(sets, attacker, victim, graphNumbers);
    result.problem = search.problem;
    result.rows.resize(m_set.rows.size());
    const PartnerNumbers partner = MeasurePartner(attacker, victim);
    for (std::size_t r = 0U; r < m_set.rows.size(); ++r) {
        TakedownTestRow& row = result.rows[r];
        row.row = r;
        if (!result.problem.empty()) {
            row.reason = result.problem;
            continue;
        }
        for (const TraversalCondition& condition : m_set.rows[r].pair.start) {
            double value = 0.0;
            const bool known = IsPartnerName(condition.name) ? PartnerNumber(partner, condition.name, value) : (graphNumbers && graphNumbers(condition.name, value));
            if (!known) {
                row.reason = "no value for " + condition.name;
                break;
            }
            if (!std::isfinite(value) || (condition.hasMin && value < condition.min) || (condition.hasMax && value > condition.max)) {
                row.reason = condition.name + " is " + Number(value) + ", needs " + Range(condition);
                break;
            }
        }
    }
    for (const TakedownCandidate& candidate : search.candidates) {
        TakedownTestRow& row = result.rows[candidate.row];
        row.fits = true;
        row.reason.clear();
        row.margin = candidate.margin;
        result.ranked.push_back(candidate.row);
        const TakedownAlignment alignment = AlignTakedown(m_set.rows[candidate.row], attacker, victim);
        if (alignment.valid) {
            row.ready = alignment.ready;
            row.attackerGround = alignment.attackerGap.ground;
            row.victimGround = alignment.victimGap.ground;
        }
    }
    return result;
}

} // namespace AE::PoseDrive
