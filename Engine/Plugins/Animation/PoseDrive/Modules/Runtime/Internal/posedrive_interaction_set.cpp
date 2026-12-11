// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "posedrive_interaction_set.h"

#include "posedrive_json.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace AE::PoseDrive {

namespace {

constexpr std::size_t kMaximumNameBytes = 64U;
constexpr double kLimit = 1.0e9;
constexpr float kMaximumPosition = 10000.0F;
constexpr float kMaximumYaw = 1000.0F;
constexpr float kMaximumLinkWeight = 1000.0F;

[[nodiscard]] bool IsName(const std::string_view value) noexcept {
    if (value.empty() || value.size() > kMaximumNameBytes) {
        return false;
    }
    return std::all_of(value.begin(), value.end(), [](const char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
    });
}

[[nodiscard]] bool IsClipId(const std::string_view value) noexcept {
    return !value.empty() && value.size() <= kMaximumClipIdBytes &&
           std::none_of(value.begin(), value.end(), [](const char c) { return static_cast<unsigned char>(c) < 0x20U; });
}

[[nodiscard]] bool StartsWith(const std::string_view text, const std::string_view prefix) noexcept {
    return text.size() >= prefix.size() && text.substr(0U, prefix.size()) == prefix;
}

[[nodiscard]] bool GoodPoint(const Math::Vector3& v) noexcept {
    return Math::IsFinite(v) && std::fabs(v.x) <= kMaximumPosition && std::fabs(v.y) <= kMaximumPosition && std::fabs(v.z) <= kMaximumPosition;
}

[[nodiscard]] InteractionResult Fail(const InteractionCode code, std::string field, std::string message) {
    return InteractionResult{code, std::move(field), std::move(message)};
}

[[nodiscard]] InteractionResult FromJson(const Json::Status& status) {
    if (!status) {
        return InteractionResult{InteractionCode::Valid, {}, {}};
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

/// A member `key` that is an array of three finite numbers.
[[nodiscard]] InteractionResult ReadPoint(const Json::Value& object, const std::string& path, const char* key, Math::Vector3& out) {
    const Json::Value* array = nullptr;
    if (InteractionResult result = FromJson(Json::ReadArray(object, path, key, true, array)); !result.IsValid()) {
        return result;
    }
    const std::string at = Json::Join(path, key);
    if (array->size() != 3U) {
        return Fail(InteractionCode::OutOfRange, at, "Expected three numbers: x, y, z.");
    }
    std::array<float, 3> values{};
    for (std::size_t i = 0U; i < 3U; ++i) {
        const Json::Value& item = (*array)[i];
        if (!item.is_number()) {
            return Fail(InteractionCode::WrongType, at, "Expected three numbers: x, y, z.");
        }
        const double number = item.get<double>();
        if (!std::isfinite(number) || std::fabs(number) > kMaximumPosition) {
            return Fail(InteractionCode::OutOfRange, at, "The numbers must be finite and within 10000.");
        }
        values[i] = static_cast<float>(number);
    }
    out = Math::Vector3{values[0], values[1], values[2]};
    return InteractionResult{InteractionCode::Valid, {}, {}};
}

[[nodiscard]] Json::Value PointJson(const Math::Vector3& v) {
    Json::Value array = Json::Value::array();
    array.push_back(v.x);
    array.push_back(v.y);
    array.push_back(v.z);
    return array;
}

} // namespace

bool IsPartnerName(const std::string_view name) noexcept {
    return name == "partner.distance" || name == "partner.height" || name == "partner.bearing" || name == "partner.facing" ||
           name == "partner.angle" || name == "partner.turn";
}

const InteractionRole* FindRole(const InteractionSet& set, const std::string_view roleId) noexcept {
    const auto found = std::find_if(set.roles.begin(), set.roles.end(), [&](const InteractionRole& role) { return role.id == roleId; });
    return found == set.roles.end() ? nullptr : &*found;
}

const InteractionContact* FindContact(const InteractionRole& role, const std::string_view contactId) noexcept {
    const auto found =
        std::find_if(role.contacts.begin(), role.contacts.end(), [&](const InteractionContact& contact) { return contact.id == contactId; });
    return found == role.contacts.end() ? nullptr : &*found;
}

const InteractionRole& LeaderOf(const InteractionSet& set) noexcept {
    const InteractionRole* named = set.leader.empty() ? nullptr : FindRole(set, set.leader);
    return named != nullptr ? *named : set.roles.front();
}

std::string LibraryPathProblem(const std::string& path) {
    if (path.empty()) {
        return {};
    }
    if (path.size() > 260U || std::ranges::any_of(path, [](const char c) { return static_cast<unsigned char>(c) < 0x20U; })) {
        return "the library path must be at most 260 characters without control characters";
    }
    if (path.front() == '/' || path.front() == '\\' || (path.size() > 1U && path[1] == ':')) {
        return "the library path must be from the project's content root, not absolute";
    }
    std::size_t start = 0U;
    while (start <= path.size()) {
        const std::size_t end = path.find_first_of("/\\", start);
        const std::string_view part = std::string_view{path}.substr(start, end == std::string::npos ? std::string::npos : end - start);
        if (part == "..") {
            return "the library path must not go up with \"..\"";
        }
        if (end == std::string::npos) {
            break;
        }
        start = end + 1U;
    }
    const std::string_view libraryPath{path};
    constexpr std::string_view kNativeSuffix = ".asset";
    constexpr std::string_view kOlderSuffix = ".acast";
    // The host verifies the native envelope kind when it reads the library. An older
    // saved .acast path remains valid; do not rewrite it or guess a new asset path.
    if (libraryPath.size() <= kNativeSuffix.size() || (!libraryPath.ends_with(kNativeSuffix) && !libraryPath.ends_with(kOlderSuffix))) {
        return "the library must be an Animation Library asset";
    }
    return {};
}

std::string ValidateInteractionSet(const InteractionSet& set) {
    if (!IsName(set.id)) {
        return "the interaction needs an id of 1 to 64 letters, digits, '_', '-' or '.'";
    }
    if (std::string problem = LibraryPathProblem(set.library); !problem.empty()) {
        return problem;
    }
    if (set.roles.size() < kMinimumInteractionRoles || set.roles.size() > kMaximumInteractionRoles) {
        return "the interaction needs " + std::to_string(kMinimumInteractionRoles) + " to " + std::to_string(kMaximumInteractionRoles) + " roles";
    }
    for (std::size_t r = 0U; r < set.roles.size(); ++r) {
        const InteractionRole& role = set.roles[r];
        const std::string where = "role " + std::to_string(r) + (role.id.empty() ? std::string{} : " \"" + role.id + "\"");
        if (!IsName(role.id)) {
            return where + ": the id needs 1 to 64 letters, digits, '_', '-' or '.'";
        }
        for (std::size_t other = 0U; other < r; ++other) {
            if (set.roles[other].id == role.id) {
                return where + ": the id is used twice";
            }
        }
        if (!IsClipId(role.clip)) {
            return where + ": it needs the id of the clip it plays (1 to " + std::to_string(kMaximumClipIdBytes) + " characters)";
        }
        if (!GoodPoint(role.anchor.position) || !std::isfinite(role.anchor.yaw) || std::fabs(role.anchor.yaw) > kMaximumYaw) {
            return where + ": the anchor must be finite and within 10000 m";
        }
        if (role.contacts.size() > kMaximumRoleContacts) {
            return where + ": at most " + std::to_string(kMaximumRoleContacts) + " contacts";
        }
        for (std::size_t c = 0U; c < role.contacts.size(); ++c) {
            const InteractionContact& contact = role.contacts[c];
            if (!IsName(contact.id)) {
                return where + ", contact " + std::to_string(c) + ": the id needs 1 to 64 letters, digits, '_', '-' or '.'";
            }
            for (std::size_t other = 0U; other < c; ++other) {
                if (role.contacts[other].id == contact.id) {
                    return where + ": the contact \"" + contact.id + "\" is used twice";
                }
            }
            if (!GoodPoint(contact.position)) {
                return where + ", contact \"" + contact.id + "\": the position must be finite and within 10000 m";
            }
        }
    }
    if (!set.leader.empty() && FindRole(set, set.leader) == nullptr) {
        return "the leader \"" + set.leader + "\" is not a role";
    }
    if (set.links.size() > kMaximumContactLinks) {
        return "at most " + std::to_string(kMaximumContactLinks) + " contact links";
    }
    for (std::size_t l = 0U; l < set.links.size(); ++l) {
        const ContactLink& link = set.links[l];
        const std::string where = "link " + std::to_string(l);
        const InteractionRole* from = FindRole(set, link.fromRole);
        const InteractionRole* to = FindRole(set, link.toRole);
        if (from == nullptr || to == nullptr) {
            return where + ": \"" + (from == nullptr ? link.fromRole : link.toRole) + "\" is not a role";
        }
        if (from == to) {
            return where + ": a link joins two different roles";
        }
        if (FindContact(*from, link.fromContact) == nullptr) {
            return where + ": the role \"" + from->id + "\" has no contact \"" + link.fromContact + "\"";
        }
        if (FindContact(*to, link.toContact) == nullptr) {
            return where + ": the role \"" + to->id + "\" has no contact \"" + link.toContact + "\"";
        }
        if (!std::isfinite(link.weight) || link.weight <= 0.0F || link.weight > kMaximumLinkWeight) {
            return where + ": the weight must be above 0 and at most " + std::to_string(static_cast<int>(kMaximumLinkWeight));
        }
        for (std::size_t other = 0U; other < l; ++other) {
            const ContactLink& earlier = set.links[other];
            if (earlier.fromRole == link.fromRole && earlier.fromContact == link.fromContact && earlier.toRole == link.toRole &&
                earlier.toContact == link.toContact) {
                return where + ": it repeats link " + std::to_string(other);
            }
        }
    }
    if (set.start.size() > kMaximumStartConditions) {
        return "at most " + std::to_string(kMaximumStartConditions) + " start conditions";
    }
    for (std::size_t c = 0U; c < set.start.size(); ++c) {
        const TraversalCondition& condition = set.start[c];
        const std::string where = "start condition " + std::to_string(c);
        if (!IsName(condition.name)) {
            return where + ": the name needs 1 to 64 letters, digits, '_', '-' or '.'";
        }
        if (StartsWith(condition.name, "partner.") && !IsPartnerName(condition.name)) {
            return where + ": \"" + condition.name + "\" is not a partner number";
        }
        if (!condition.hasMin && !condition.hasMax) {
            return where + ": give a min, a max or both";
        }
        if ((condition.hasMin && !std::isfinite(condition.min)) || (condition.hasMax && !std::isfinite(condition.max)) ||
            std::fabs(condition.min) > kLimit || std::fabs(condition.max) > kLimit) {
            return where + ": the limits must be finite numbers";
        }
        if (condition.hasMin && condition.hasMax && condition.min > condition.max) {
            return where + ": min is above max";
        }
    }
    if (!std::isfinite(set.correction.from) || !std::isfinite(set.correction.to) || set.correction.from < 0.0F ||
        set.correction.to > 1.0F || set.correction.from > set.correction.to) {
        return "the correction window must lie inside 0 to 1 with from not above to";
    }
    return {};
}

InteractionResult ParseInteractionSet(const std::string_view jsonText, InteractionSet& out) {
    if (jsonText.size() > kMaximumInteractionFileBytes) {
        return Fail(InteractionCode::FileTooLarge, {}, "The interaction is larger than " + std::to_string(kMaximumInteractionFileBytes) + " bytes.");
    }
    const Json::Value root = Json::Value::parse(jsonText.begin(), jsonText.end(), nullptr, /*allow_exceptions=*/false);
    if (root.is_discarded()) {
        return Fail(InteractionCode::ParseError, {}, "The interaction is not valid JSON.");
    }
    if (!root.is_object()) {
        return Fail(InteractionCode::WrongType, {}, "Expected a JSON object at the top level.");
    }
    InteractionResult result =
        FromJson(Json::RejectUnknownFields(root, {}, {"schemaVersion", "id", "library", "leader", "roles", "links", "start", "correction"}));
    if (!result.IsValid()) {
        return result;
    }
    InteractionSet set;
    std::uint32_t version = 0U;
    result = FromJson(Json::ReadUnsigned32(root, {}, "schemaVersion", true, version));
    if (!result.IsValid()) {
        return result;
    }
    if (version != kInteractionSchemaVersion) {
        return Fail(InteractionCode::OutOfRange, "schemaVersion", "Only interaction schema version 1 is supported.");
    }
    result = FromJson(Json::ReadString(root, {}, "id", true, set.id));
    if (result.IsValid()) {
        result = FromJson(Json::ReadString(root, {}, "library", false, set.library));
    }
    if (result.IsValid()) {
        result = FromJson(Json::ReadString(root, {}, "leader", false, set.leader));
    }
    const Json::Value* roles = nullptr;
    const Json::Value* links = nullptr;
    const Json::Value* start = nullptr;
    const Json::Value* correction = nullptr;
    if (result.IsValid()) {
        result = FromJson(Json::ReadArray(root, {}, "roles", true, roles));
    }
    if (result.IsValid()) {
        result = FromJson(Json::ReadArray(root, {}, "links", false, links));
    }
    if (result.IsValid()) {
        result = FromJson(Json::ReadArray(root, {}, "start", false, start));
    }
    if (result.IsValid()) {
        result = FromJson(Json::ReadObject(root, {}, "correction", correction));
    }
    if (!result.IsValid()) {
        return result;
    }
    if (roles->size() > kMaximumInteractionRoles || (links != nullptr && links->size() > kMaximumContactLinks) ||
        (start != nullptr && start->size() > kMaximumStartConditions)) {
        return Fail(InteractionCode::OutOfRange, {}, "Too many roles, links or start conditions.");
    }
    for (std::size_t r = 0U; r < roles->size(); ++r) {
        const Json::Value& json = (*roles)[r];
        const std::string path = "roles[" + std::to_string(r) + "]";
        if (!json.is_object()) {
            return Fail(InteractionCode::WrongType, path, "Expected an object.");
        }
        result = FromJson(Json::RejectUnknownFields(json, path, {"id", "clip", "anchor", "contacts"}));
        InteractionRole role;
        if (result.IsValid()) {
            result = FromJson(Json::ReadString(json, path, "id", true, role.id));
        }
        if (result.IsValid()) {
            result = FromJson(Json::ReadString(json, path, "clip", true, role.clip));
        }
        const Json::Value* anchor = nullptr;
        const Json::Value* contacts = nullptr;
        if (result.IsValid()) {
            result = FromJson(Json::ReadObject(json, path, "anchor", anchor));
        }
        if (result.IsValid() && anchor != nullptr) {
            const std::string at = Json::Join(path, "anchor");
            result = FromJson(Json::RejectUnknownFields(*anchor, at, {"position", "yaw"}));
            if (result.IsValid()) {
                result = ReadPoint(*anchor, at, "position", role.anchor.position);
            }
            double yaw = 0.0;
            if (result.IsValid()) {
                result = FromJson(Json::ReadNumber(*anchor, at, "yaw", false, -kMaximumYaw, true, kMaximumYaw, yaw));
                role.anchor.yaw = static_cast<float>(yaw);
            }
        }
        if (result.IsValid()) {
            result = FromJson(Json::ReadArray(json, path, "contacts", false, contacts));
        }
        if (!result.IsValid()) {
            return result;
        }
        if (contacts != nullptr) {
            if (contacts->size() > kMaximumRoleContacts) {
                return Fail(InteractionCode::OutOfRange, Json::Join(path, "contacts"), "At most " + std::to_string(kMaximumRoleContacts) + " contacts.");
            }
            for (std::size_t c = 0U; c < contacts->size(); ++c) {
                const Json::Value& item = (*contacts)[c];
                const std::string at = Json::Join(path, "contacts") + "[" + std::to_string(c) + "]";
                if (!item.is_object()) {
                    return Fail(InteractionCode::WrongType, at, "Expected an object.");
                }
                result = FromJson(Json::RejectUnknownFields(item, at, {"id", "position"}));
                InteractionContact contact;
                if (result.IsValid()) {
                    result = FromJson(Json::ReadString(item, at, "id", true, contact.id));
                }
                if (result.IsValid()) {
                    result = ReadPoint(item, at, "position", contact.position);
                }
                if (!result.IsValid()) {
                    return result;
                }
                role.contacts.push_back(std::move(contact));
            }
        }
        set.roles.push_back(std::move(role));
    }
    if (links != nullptr) {
        for (std::size_t l = 0U; l < links->size(); ++l) {
            const Json::Value& item = (*links)[l];
            const std::string at = "links[" + std::to_string(l) + "]";
            if (!item.is_object()) {
                return Fail(InteractionCode::WrongType, at, "Expected an object.");
            }
            result = FromJson(Json::RejectUnknownFields(item, at, {"fromRole", "fromContact", "toRole", "toContact", "weight"}));
            ContactLink link;
            if (result.IsValid()) {
                result = FromJson(Json::ReadString(item, at, "fromRole", true, link.fromRole));
            }
            if (result.IsValid()) {
                result = FromJson(Json::ReadString(item, at, "fromContact", true, link.fromContact));
            }
            if (result.IsValid()) {
                result = FromJson(Json::ReadString(item, at, "toRole", true, link.toRole));
            }
            if (result.IsValid()) {
                result = FromJson(Json::ReadString(item, at, "toContact", true, link.toContact));
            }
            double weight = link.weight;
            if (result.IsValid()) {
                result = FromJson(Json::ReadNumber(item, at, "weight", false, 0.0, false, kMaximumLinkWeight, weight));
                link.weight = static_cast<float>(weight);
            }
            if (!result.IsValid()) {
                return result;
            }
            set.links.push_back(std::move(link));
        }
    }
    if (start != nullptr) {
        for (std::size_t c = 0U; c < start->size(); ++c) {
            const Json::Value& item = (*start)[c];
            const std::string at = "start[" + std::to_string(c) + "]";
            if (!item.is_object()) {
                return Fail(InteractionCode::WrongType, at, "Expected an object.");
            }
            result = FromJson(Json::RejectUnknownFields(item, at, {"name", "min", "max"}));
            TraversalCondition condition;
            if (result.IsValid()) {
                result = FromJson(Json::ReadString(item, at, "name", true, condition.name));
            }
            if (result.IsValid()) {
                result = FromJson(Json::ReadNumber(item, at, "min", false, -kLimit, true, kLimit, condition.min));
                condition.hasMin = item.contains("min");
            }
            if (result.IsValid()) {
                result = FromJson(Json::ReadNumber(item, at, "max", false, -kLimit, true, kLimit, condition.max));
                condition.hasMax = item.contains("max");
            }
            if (!result.IsValid()) {
                return result;
            }
            set.start.push_back(std::move(condition));
        }
    }
    if (correction != nullptr) {
        result = FromJson(Json::RejectUnknownFields(*correction, "correction", {"from", "to"}));
        double from = set.correction.from;
        double to = set.correction.to;
        if (result.IsValid()) {
            result = FromJson(Json::ReadNumber(*correction, "correction", "from", false, 0.0, true, 1.0, from));
        }
        if (result.IsValid()) {
            result = FromJson(Json::ReadNumber(*correction, "correction", "to", false, 0.0, true, 1.0, to));
        }
        if (!result.IsValid()) {
            return result;
        }
        set.correction = CorrectionWindow{static_cast<float>(from), static_cast<float>(to)};
    }
    if (std::string problem = ValidateInteractionSet(set); !problem.empty()) {
        return Fail(InteractionCode::Invalid, {}, std::move(problem));
    }
    out = std::move(set);
    return InteractionResult{InteractionCode::Valid, {}, {}};
}

std::string WriteInteractionSetJson(const InteractionSet& set) {
    Json::Value root = Json::Value::object();
    root["schemaVersion"] = kInteractionSchemaVersion;
    root["id"] = set.id;
    if (!set.library.empty()) {
        root["library"] = set.library;
    }
    if (!set.leader.empty()) {
        root["leader"] = set.leader;
    }
    Json::Value roles = Json::Value::array();
    for (const InteractionRole& role : set.roles) {
        Json::Value json = Json::Value::object();
        json["id"] = role.id;
        json["clip"] = role.clip;
        Json::Value anchor = Json::Value::object();
        anchor["position"] = PointJson(role.anchor.position);
        anchor["yaw"] = role.anchor.yaw;
        json["anchor"] = std::move(anchor);
        Json::Value contacts = Json::Value::array();
        for (const InteractionContact& contact : role.contacts) {
            Json::Value item = Json::Value::object();
            item["id"] = contact.id;
            item["position"] = PointJson(contact.position);
            contacts.push_back(std::move(item));
        }
        json["contacts"] = std::move(contacts);
        roles.push_back(std::move(json));
    }
    root["roles"] = std::move(roles);
    Json::Value links = Json::Value::array();
    for (const ContactLink& link : set.links) {
        Json::Value item = Json::Value::object();
        item["fromRole"] = link.fromRole;
        item["fromContact"] = link.fromContact;
        item["toRole"] = link.toRole;
        item["toContact"] = link.toContact;
        item["weight"] = link.weight;
        links.push_back(std::move(item));
    }
    root["links"] = std::move(links);
    Json::Value start = Json::Value::array();
    for (const TraversalCondition& condition : set.start) {
        Json::Value item = Json::Value::object();
        item["name"] = condition.name;
        if (condition.hasMin) {
            item["min"] = condition.min;
        }
        if (condition.hasMax) {
            item["max"] = condition.max;
        }
        start.push_back(std::move(item));
    }
    root["start"] = std::move(start);
    Json::Value correction = Json::Value::object();
    correction["from"] = set.correction.from;
    correction["to"] = set.correction.to;
    root["correction"] = std::move(correction);
    return root.dump(2);
}

} // namespace AE::PoseDrive
