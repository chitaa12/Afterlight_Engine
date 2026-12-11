// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "posedrive_takedown_set.h"

#include "posedrive_json.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace AE::PoseDrive {

namespace {

constexpr std::size_t kMaximumNameBytes = 64U;
constexpr float kMaximumBlend = 10.0F;
constexpr float kMaximumImpulse = 100.0F;
constexpr float kMaximumToleranceGround = 100.0F;
constexpr float kMaximumToleranceTurn = 3.2F;

[[nodiscard]] bool IsName(const std::string_view value) noexcept {
    if (value.empty() || value.size() > kMaximumNameBytes) {
        return false;
    }
    return std::all_of(value.begin(), value.end(), [](const char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
    });
}

[[nodiscard]] InteractionResult Fail(const InteractionCode code, std::string field, std::string message) {
    return InteractionResult{code, std::move(field), std::move(message)};
}

[[nodiscard]] InteractionResult Ok() {
    return InteractionResult{InteractionCode::Valid, {}, {}};
}

[[nodiscard]] InteractionResult FromJson(const Json::Status& status) {
    if (!status) {
        return Ok();
    }
    switch (status->kind) {
    case Json::ErrorKind::Missing:
        return Fail(InteractionCode::MissingField, status->field, status->message);
    case Json::ErrorKind::OutOfRange:
        return Fail(InteractionCode::OutOfRange, status->field, status->message);
    case Json::ErrorKind::Unknown:
        return Fail(InteractionCode::UnknownField, status->field, status->message);
    case Json::ErrorKind::WrongType:
        break;
    }
    return Fail(InteractionCode::WrongType, status->field, status->message);
}

[[nodiscard]] std::string HandoffProblem(const Handoff& handoff, const std::string& where) {
    if (!std::isfinite(handoff.blend) || handoff.blend < 0.0F || handoff.blend > kMaximumBlend) {
        return where + ": the blend must be from 0 to 10 seconds";
    }
    if (handoff.kind == HandoffKind::Clip && handoff.clip.empty()) {
        return where + ": a handoff to a clip needs the clip";
    }
    if (handoff.kind != HandoffKind::Clip && !handoff.clip.empty()) {
        return where + ": only a handoff to a clip names a clip";
    }
    if (!Math::IsFinite(handoff.impulse) || std::fabs(handoff.impulse.x) > kMaximumImpulse || std::fabs(handoff.impulse.y) > kMaximumImpulse ||
        std::fabs(handoff.impulse.z) > kMaximumImpulse) {
        return where + ": the push must be finite and within 100 m/s";
    }
    if (handoff.kind != HandoffKind::Ragdoll && handoff.impulse != Math::Vector3{}) {
        return where + ": only a handoff to the ragdoll has a push";
    }
    return {};
}

const char* KindName(const HandoffKind kind) noexcept {
    switch (kind) {
    case HandoffKind::Release:
        return "release";
    case HandoffKind::Ragdoll:
        return "ragdoll";
    case HandoffKind::Clip:
        return "clip";
    }
    return "release";
}

const char* SideName(const AnchorSide side) noexcept {
    switch (side) {
    case AnchorSide::Between:
        return "between";
    case AnchorSide::Attacker:
        return "attacker";
    case AnchorSide::Victim:
        return "victim";
    }
    return "between";
}

[[nodiscard]] InteractionResult ReadHandoff(const Json::Value& json, const std::string& path, Handoff& out) {
    if (!json.is_object()) {
        return Fail(InteractionCode::WrongType, path, "Expected an object.");
    }
    InteractionResult result = FromJson(Json::RejectUnknownFields(json, path, {"kind", "clip", "blend", "impulse"}));
    if (!result.IsValid()) {
        return result;
    }
    Handoff handoff;
    std::string kind = KindName(handoff.kind);
    result = FromJson(Json::ReadString(json, path, "kind", false, kind));
    if (!result.IsValid()) {
        return result;
    }
    if (kind == "release") {
        handoff.kind = HandoffKind::Release;
    } else if (kind == "ragdoll") {
        handoff.kind = HandoffKind::Ragdoll;
    } else if (kind == "clip") {
        handoff.kind = HandoffKind::Clip;
    } else {
        return Fail(InteractionCode::OutOfRange, Json::Join(path, "kind"), "Expected \"release\", \"ragdoll\" or \"clip\".");
    }
    result = FromJson(Json::ReadString(json, path, "clip", false, handoff.clip));
    double blend = handoff.blend;
    if (result.IsValid()) {
        result = FromJson(Json::ReadNumber(json, path, "blend", false, 0.0, true, kMaximumBlend, blend));
        handoff.blend = static_cast<float>(blend);
    }
    const Json::Value* impulse = nullptr;
    if (result.IsValid()) {
        result = FromJson(Json::ReadArray(json, path, "impulse", false, impulse));
    }
    if (!result.IsValid()) {
        return result;
    }
    if (impulse != nullptr) {
        const std::string at = Json::Join(path, "impulse");
        if (impulse->size() != 3U) {
            return Fail(InteractionCode::OutOfRange, at, "Expected three numbers: x, y, z.");
        }
        float values[3] = {};
        for (std::size_t i = 0U; i < 3U; ++i) {
            const Json::Value& item = (*impulse)[i];
            if (!item.is_number()) {
                return Fail(InteractionCode::WrongType, at, "Expected three numbers: x, y, z.");
            }
            const double number = item.get<double>();
            if (!std::isfinite(number) || std::fabs(number) > kMaximumImpulse) {
                return Fail(InteractionCode::OutOfRange, at, "The numbers must be finite and within 100.");
            }
            values[i] = static_cast<float>(number);
        }
        handoff.impulse = Math::Vector3{values[0], values[1], values[2]};
    }
    out = std::move(handoff);
    return Ok();
}

[[nodiscard]] InteractionResult ReadHandoffPair(const Json::Value& row, const std::string& path, const char* key, HandoffPair& out) {
    const Json::Value* object = nullptr;
    if (InteractionResult result = FromJson(Json::ReadObject(row, path, key, object)); !result.IsValid() || object == nullptr) {
        return result;
    }
    const std::string at = Json::Join(path, key);
    if (InteractionResult result = FromJson(Json::RejectUnknownFields(*object, at, {"attacker", "victim"})); !result.IsValid()) {
        return result;
    }
    for (const char* who : {"attacker", "victim"}) {
        const auto found = object->find(who);
        if (found == object->end()) {
            continue;
        }
        if (InteractionResult result = ReadHandoff(*found, Json::Join(at, who), who[0] == 'a' ? out.attacker : out.victim); !result.IsValid()) {
            return result;
        }
    }
    return Ok();
}

[[nodiscard]] Json::Value HandoffJson(const Handoff& handoff) {
    Json::Value json = Json::Value::object();
    json["kind"] = KindName(handoff.kind);
    if (!handoff.clip.empty()) {
        json["clip"] = handoff.clip;
    }
    json["blend"] = handoff.blend;
    if (handoff.kind == HandoffKind::Ragdoll) {
        json["impulse"] = Json::Value::array({handoff.impulse.x, handoff.impulse.y, handoff.impulse.z});
    }
    return json;
}

[[nodiscard]] Json::Value HandoffPairJson(const HandoffPair& pair) {
    Json::Value json = Json::Value::object();
    json["attacker"] = HandoffJson(pair.attacker);
    json["victim"] = HandoffJson(pair.victim);
    return json;
}

} // namespace

std::string ValidateTakedownSet(const TakedownSet& set) {
    if (!IsName(set.id)) {
        return "the id must be 1 to 64 letters, digits, '_', '-' or '.'";
    }
    if (std::string problem = LibraryPathProblem(set.library); !problem.empty()) {
        return problem;
    }
    if (set.rows.empty() || set.rows.size() > kMaximumTakedownRows) {
        return "an interaction set has 1 to " + std::to_string(kMaximumTakedownRows) + " rows";
    }
    for (std::size_t r = 0U; r < set.rows.size(); ++r) {
        const TakedownRow& row = set.rows[r];
        const std::string where = "rows[" + std::to_string(r) + "]";
        if (!IsName(row.id)) {
            return where + ": the id must be 1 to 64 letters, digits, '_', '-' or '.'";
        }
        for (std::size_t earlier = 0U; earlier < r; ++earlier) {
            if (set.rows[earlier].id == row.id) {
                return where + ": the row \"" + row.id + "\" is given twice";
            }
        }
        if (row.attacker == row.victim) {
            return where + ": the attacker and the victim are the same role";
        }
        if (row.pair.id != row.id) {
            return where + ": the pair must have the row's id";
        }
        if (std::string problem = ValidateInteractionSet(row.pair); !problem.empty()) {
            return where + ".pair: " + problem;
        }
        if (row.pair.roles.size() != 2U) {
            return where + ".pair: an interaction needs two roles";
        }
        if (FindRole(row.pair, row.attacker) == nullptr || FindRole(row.pair, row.victim) == nullptr) {
            return where + ": the attacker and the victim must be roles of the pair";
        }
        if (LeaderOf(row.pair).id != row.attacker) {
            return where + ".pair: the attacker leads";
        }
        if (!std::isfinite(row.toleranceGround) || row.toleranceGround <= 0.0F || row.toleranceGround > kMaximumToleranceGround ||
            !std::isfinite(row.toleranceTurn) || row.toleranceTurn <= 0.0F || row.toleranceTurn > kMaximumToleranceTurn) {
            return where + ": the tolerances must be above 0 (ground up to 100 m, turn up to 3.2 rad)";
        }
        for (const auto& [name, handoff] : {std::pair<const char*, const Handoff*>{"exit.attacker", &row.exit.attacker},
                                           {"exit.victim", &row.exit.victim},
                                           {"interrupted.attacker", &row.interrupted.attacker},
                                           {"interrupted.victim", &row.interrupted.victim}}) {
            if (std::string problem = HandoffProblem(*handoff, where + "." + name); !problem.empty()) {
                return problem;
            }
        }
    }
    return {};
}

InteractionResult ParseTakedownSet(const std::string_view jsonText, TakedownSet& out) {
    if (jsonText.size() > kMaximumTakedownFileBytes) {
        return Fail(InteractionCode::FileTooLarge, {}, "The legacy Interaction set is larger than " + std::to_string(kMaximumTakedownFileBytes) + " bytes.");
    }
    const Json::Value root = Json::Value::parse(jsonText.begin(), jsonText.end(), nullptr, /*allow_exceptions=*/false);
    if (root.is_discarded()) {
        return Fail(InteractionCode::ParseError, {}, "The legacy Interaction set is not valid JSON.");
    }
    if (!root.is_object()) {
        return Fail(InteractionCode::WrongType, {}, "Expected a JSON object at the top level.");
    }
    InteractionResult result = FromJson(Json::RejectUnknownFields(root, {}, {"schemaVersion", "id", "library", "rows"}));
    if (!result.IsValid()) {
        return result;
    }
    std::uint32_t version = 0U;
    result = FromJson(Json::ReadUnsigned32(root, {}, "schemaVersion", true, version));
    if (!result.IsValid()) {
        return result;
    }
    if (version != kTakedownSchemaVersion) {
        return Fail(InteractionCode::OutOfRange, "schemaVersion", "Only version 1 of the legacy Interaction schema is supported.");
    }
    TakedownSet set;
    const Json::Value* rows = nullptr;
    result = FromJson(Json::ReadString(root, {}, "id", true, set.id));
    if (result.IsValid()) {
        result = FromJson(Json::ReadString(root, {}, "library", false, set.library));
    }
    if (result.IsValid()) {
        result = FromJson(Json::ReadArray(root, {}, "rows", true, rows));
    }
    if (!result.IsValid()) {
        return result;
    }
    if (rows->size() > kMaximumTakedownRows) {
        return Fail(InteractionCode::OutOfRange, "rows", "At most " + std::to_string(kMaximumTakedownRows) + " rows.");
    }
    for (std::size_t r = 0U; r < rows->size(); ++r) {
        const Json::Value& json = (*rows)[r];
        const std::string path = "rows[" + std::to_string(r) + "]";
        if (!json.is_object()) {
            return Fail(InteractionCode::WrongType, path, "Expected an object.");
        }
        result = FromJson(Json::RejectUnknownFields(json, path, {"id", "attacker", "victim", "pair", "anchor", "tolerance", "exit", "interrupted"}));
        TakedownRow row;
        if (result.IsValid()) {
            result = FromJson(Json::ReadString(json, path, "id", true, row.id));
        }
        if (result.IsValid()) {
            result = FromJson(Json::ReadString(json, path, "attacker", true, row.attacker));
        }
        if (result.IsValid()) {
            result = FromJson(Json::ReadString(json, path, "victim", true, row.victim));
        }
        const Json::Value* pair = nullptr;
        if (result.IsValid()) {
            result = FromJson(Json::ReadObject(json, path, "pair", pair));
            if (result.IsValid() && pair == nullptr) {
                result = Fail(InteractionCode::MissingField, Json::Join(path, "pair"), "Required field is missing.");
            }
        }
        std::string anchor = SideName(row.anchor);
        if (result.IsValid()) {
            result = FromJson(Json::ReadString(json, path, "anchor", false, anchor));
        }
        if (result.IsValid()) {
            if (anchor == "between") {
                row.anchor = AnchorSide::Between;
            } else if (anchor == "attacker") {
                row.anchor = AnchorSide::Attacker;
            } else if (anchor == "victim") {
                row.anchor = AnchorSide::Victim;
            } else {
                result = Fail(InteractionCode::OutOfRange, Json::Join(path, "anchor"), "Expected \"between\", \"attacker\" or \"victim\".");
            }
        }
        const Json::Value* tolerance = nullptr;
        if (result.IsValid()) {
            result = FromJson(Json::ReadObject(json, path, "tolerance", tolerance));
        }
        if (result.IsValid() && tolerance != nullptr) {
            const std::string at = Json::Join(path, "tolerance");
            result = FromJson(Json::RejectUnknownFields(*tolerance, at, {"ground", "turn"}));
            double ground = row.toleranceGround;
            double turn = row.toleranceTurn;
            if (result.IsValid()) {
                result = FromJson(Json::ReadNumber(*tolerance, at, "ground", false, 0.0, false, kMaximumToleranceGround, ground));
            }
            if (result.IsValid()) {
                result = FromJson(Json::ReadNumber(*tolerance, at, "turn", false, 0.0, false, kMaximumToleranceTurn, turn));
            }
            row.toleranceGround = static_cast<float>(ground);
            row.toleranceTurn = static_cast<float>(turn);
        }
        if (result.IsValid()) {
            result = ReadHandoffPair(json, path, "exit", row.exit);
        }
        if (result.IsValid()) {
            result = ReadHandoffPair(json, path, "interrupted", row.interrupted);
        }
        if (!result.IsValid()) {
            return result;
        }
        // The pair is an interaction set under the row's id.
        Json::Value embedded = *pair;
        embedded["schemaVersion"] = kInteractionSchemaVersion;
        embedded["id"] = row.id;
        if (embedded.contains("leader") && embedded["leader"] != row.attacker) {
            return Fail(InteractionCode::Invalid, Json::Join(path, "pair.leader"), "The attacker leads.");
        }
        embedded["leader"] = row.attacker;
        const InteractionResult parsed = ParseInteractionSet(embedded.dump(), row.pair);
        if (!parsed.IsValid()) {
            return Fail(parsed.code, parsed.field.empty() ? Json::Join(path, "pair") : Json::Join(path, "pair") + "." + parsed.field, parsed.message);
        }
        set.rows.push_back(std::move(row));
    }
    if (std::string problem = ValidateTakedownSet(set); !problem.empty()) {
        return Fail(InteractionCode::Invalid, {}, problem);
    }
    out = std::move(set);
    return Ok();
}

std::string WriteTakedownSetJson(const TakedownSet& set) {
    Json::Value root = Json::Value::object();
    root["schemaVersion"] = kTakedownSchemaVersion;
    root["id"] = set.id;
    if (!set.library.empty()) {
        root["library"] = set.library;
    }
    Json::Value rows = Json::Value::array();
    for (const TakedownRow& row : set.rows) {
        Json::Value json = Json::Value::object();
        json["id"] = row.id;
        json["attacker"] = row.attacker;
        json["victim"] = row.victim;
        Json::Value pair = Json::Value::parse(WriteInteractionSetJson(row.pair));
        pair.erase("schemaVersion");
        pair.erase("id");
        pair.erase("leader");
        json["pair"] = std::move(pair);
        json["anchor"] = SideName(row.anchor);
        Json::Value tolerance = Json::Value::object();
        tolerance["ground"] = row.toleranceGround;
        tolerance["turn"] = row.toleranceTurn;
        json["tolerance"] = std::move(tolerance);
        json["exit"] = HandoffPairJson(row.exit);
        json["interrupted"] = HandoffPairJson(row.interrupted);
        rows.push_back(std::move(json));
    }
    root["rows"] = std::move(rows);
    return root.dump(2);
}

const TakedownRow* FindRow(const TakedownSet& set, const std::string_view rowId) noexcept {
    const auto found = std::ranges::find_if(set.rows, [&](const TakedownRow& row) { return row.id == rowId; });
    return found == set.rows.end() ? nullptr : &*found;
}

std::string TakedownLibrary::Set(const TakedownSet& set) {
    if (std::string problem = ValidateTakedownSet(set); !problem.empty()) {
        return problem;
    }
    auto shared = std::make_shared<const TakedownSet>(set);
    const std::scoped_lock lock(m_mutex);
    m_sets[set.id] = std::move(shared);
    return {};
}

bool TakedownLibrary::Remove(const std::string& id) {
    const std::scoped_lock lock(m_mutex);
    return m_sets.erase(id) != 0U;
}

std::shared_ptr<const TakedownSet> TakedownLibrary::Find(const std::string& id) const {
    const std::scoped_lock lock(m_mutex);
    const auto found = m_sets.find(id);
    return found == m_sets.end() ? nullptr : found->second;
}

std::vector<std::shared_ptr<const TakedownSet>> TakedownLibrary::All() const {
    std::vector<std::shared_ptr<const TakedownSet>> sets;
    {
        const std::scoped_lock lock(m_mutex);
        sets.reserve(m_sets.size());
        for (const auto& entry : m_sets) {
            sets.push_back(entry.second);
        }
    }
    std::ranges::sort(sets, [](const auto& a, const auto& b) { return a->id < b->id; });
    return sets;
}

std::size_t TakedownLibrary::Count() const {
    const std::scoped_lock lock(m_mutex);
    return m_sets.size();
}

} // namespace AE::PoseDrive
