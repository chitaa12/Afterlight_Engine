// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "posedrive_interaction_variants.h"

#include "posedrive_json.h"
#include "posedrive_takedown_set.h"

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <limits>
#include <string_view>
#include <unordered_set>
#include <utility>

namespace AE::PoseDrive {
namespace {

using Value = Json::Value;
constexpr std::uint32_t kVariantVersion = 2U;

InteractionResult Fail(InteractionCode code, std::string field, std::string message) {
    return {code, std::move(field), std::move(message)};
}

bool HasOnly(const Value& object, std::initializer_list<std::string_view> allowed) {
    if (!object.is_object()) return false;
    for (auto it = object.begin(); it != object.end(); ++it) {
        if (std::ranges::find(allowed, it.key()) == allowed.end()) return false;
    }
    return true;
}

bool ReadFloat(const Value& value, float& output) {
    if (!value.is_number()) return false;
    const double number = value.get<double>();
    if (!std::isfinite(number) || std::abs(number) > static_cast<double>(std::numeric_limits<float>::max())) {
        return false;
    }
    output = static_cast<float>(number);
    return true;
}

bool HasString(const Value& object, const char* key) {
    const auto it = object.find(key);
    return it != object.end() && it->is_string();
}

std::string_view AnchorName(const InteractionAnchor anchor) {
    switch (anchor) {
        case InteractionAnchor::Between: return "between";
        case InteractionAnchor::Initiator: return "initiator";
        case InteractionAnchor::Recipient: return "recipient";
    }
    return {};
}

std::string_view ExitName(const InteractionExitKind kind) {
    switch (kind) {
        case InteractionExitKind::Release: return "release";
        case InteractionExitKind::Ragdoll: return "ragdoll";
        case InteractionExitKind::Clip: return "clip";
    }
    return {};
}

bool ReadExit(const Value& node, InteractionExit& exit) {
    if (!HasOnly(node, {"kind", "clip", "blendSeconds", "impulse"}) || !HasString(node, "kind") ||
        !HasString(node, "clip") || !node.contains("blendSeconds") || !node.contains("impulse")) return false;
    const auto kind = node["kind"].get<std::string>();
    if (kind == "release") exit.kind = InteractionExitKind::Release;
    else if (kind == "clip") exit.kind = InteractionExitKind::Clip;
    else if (kind == "ragdoll") exit.kind = InteractionExitKind::Ragdoll;
    else return false;
    exit.clip = node["clip"].get<std::string>();
    const auto& impulse = node["impulse"];
    return ReadFloat(node["blendSeconds"], exit.blendSeconds) && impulse.is_array() && impulse.size() == 3U &&
           ReadFloat(impulse[0U], exit.impulse.x) && ReadFloat(impulse[1U], exit.impulse.y) &&
           ReadFloat(impulse[2U], exit.impulse.z);
}

bool ReadExits(const Value& node, InteractionExits& exits) {
    return HasOnly(node, {"initiator", "recipient"}) && node.contains("initiator") && node.contains("recipient") &&
           ReadExit(node["initiator"], exits.initiator) && ReadExit(node["recipient"], exits.recipient);
}

bool ReadDirected(const Value& node, DirectedInteractionProfile& directed) {
    if (!HasOnly(node, {"initiator", "recipient", "anchor", "distanceTolerance", "angleTolerance", "completed", "interrupted"}) ||
        !HasString(node, "initiator") || !HasString(node, "recipient") || !HasString(node, "anchor") ||
        !node.contains("distanceTolerance") || !node.contains("angleTolerance") ||
        !node.contains("completed") || !node.contains("interrupted")) return false;
    directed.initiator = node["initiator"].get<std::string>();
    directed.recipient = node["recipient"].get<std::string>();
    const auto anchor = node["anchor"].get<std::string>();
    if (anchor == "between") directed.anchor = InteractionAnchor::Between;
    else if (anchor == "initiator") directed.anchor = InteractionAnchor::Initiator;
    else if (anchor == "recipient") directed.anchor = InteractionAnchor::Recipient;
    else return false;
    return ReadFloat(node["distanceTolerance"], directed.approachDistanceTolerance) &&
           ReadFloat(node["angleTolerance"], directed.approachAngleTolerance) &&
           ReadExits(node["completed"], directed.completed) && ReadExits(node["interrupted"], directed.interrupted);
}

Value WriteExit(const InteractionExit& exit) {
    return {{"kind", ExitName(exit.kind)}, {"clip", exit.clip}, {"blendSeconds", exit.blendSeconds},
            {"impulse", Value::array({exit.impulse.x, exit.impulse.y, exit.impulse.z})}};
}

Value WriteExits(const InteractionExits& exits) {
    return {{"initiator", WriteExit(exits.initiator)}, {"recipient", WriteExit(exits.recipient)}};
}

Handoff LegacyExit(const InteractionExit& exit) {
    const HandoffKind type = exit.kind == InteractionExitKind::Ragdoll ? HandoffKind::Ragdoll :
                             exit.kind == InteractionExitKind::Clip ? HandoffKind::Clip : HandoffKind::Release;
    return {type, exit.clip, exit.blendSeconds, exit.impulse};
}

TakedownRow ToCompatibilityRow(const InteractionSet& pair, const DirectedInteractionProfile& directed) {
    const auto anchor = directed.anchor == InteractionAnchor::Initiator ? AnchorSide::Attacker :
                        directed.anchor == InteractionAnchor::Recipient ? AnchorSide::Victim : AnchorSide::Between;
    return TakedownRow{pair.id, directed.initiator, directed.recipient, pair, anchor,
                       directed.approachDistanceTolerance, directed.approachAngleTolerance,
                       {LegacyExit(directed.completed.initiator), LegacyExit(directed.completed.recipient)},
                       {LegacyExit(directed.interrupted.initiator), LegacyExit(directed.interrupted.recipient)}};
}

std::string ValidateDirected(const InteractionSet& pair, const DirectedInteractionProfile& directed) {
    // Keep the existing directed-runtime rules until the runtime migration lands.
    if (AnchorName(directed.anchor).empty() || ExitName(directed.completed.initiator.kind).empty() ||
        ExitName(directed.completed.recipient.kind).empty() || ExitName(directed.interrupted.initiator.kind).empty() ||
        ExitName(directed.interrupted.recipient.kind).empty()) return "invalid anchor or exit kind";
    return ValidateTakedownSet(TakedownSet{pair.id, {}, {ToCompatibilityRow(pair, directed)}});
}

} // namespace

std::string ValidateInteractionVariants(const InteractionVariants& asset) {
    if (asset.variants.empty() || asset.variants.size() > kMaximumTakedownRows) return "expected 1 to 64 variants";
    std::unordered_set<std::string_view> ids;
    for (const auto& variant : asset.variants) {
        const auto& pair = variant.pair;
        if (!pair.library.empty()) return "a variant must use the asset's shared animation library";
        if (!ids.insert(pair.id).second) return "duplicate variant id: " + pair.id;
        if (auto problem = ValidateInteractionSet(pair); !problem.empty()) return problem;
        if (variant.directed) {
            if (auto problem = ValidateDirected(pair, *variant.directed); !problem.empty()) return problem;
        }
    }
    InteractionSet identity = asset.variants.front().pair;
    identity.id = asset.id;
    identity.library = asset.library;
    return ValidateInteractionSet(identity);
}

bool ProjectDirectedInteractions(const InteractionVariants& asset, TakedownSet& playback) {
    if (!ValidateInteractionVariants(asset).empty()) {
        return false;
    }
    TakedownSet converted{asset.id, asset.library, {}};
    for (const auto& variant : asset.variants) {
        if (variant.directed) converted.rows.push_back(ToCompatibilityRow(variant.pair, *variant.directed));
    }
    if (converted.rows.empty()) {
        return false;
    }
    playback = std::move(converted);
    return true;
}

std::shared_ptr<const TakedownSet> ResolveDirectedInteractionAsset(
    const InteractionVariants* const canonical, std::shared_ptr<const TakedownSet> legacy) {
    if (canonical == nullptr) {
        return legacy;
    }
    TakedownSet projected;
    return ProjectDirectedInteractions(*canonical, projected)
        ? std::make_shared<const TakedownSet>(std::move(projected)) : nullptr;
}

InteractionResult ParseInteractionVariants(const std::string_view source, InteractionVariants& out) {
    if (source.size() > kMaximumInteractionFileBytes) return Fail(InteractionCode::FileTooLarge, {}, "interaction exceeds size limit");
    const Value root = Value::parse(source.begin(), source.end(), nullptr, false);
    if (root.is_discarded()) return Fail(InteractionCode::ParseError, {}, "interaction is not valid JSON");
    if (!root.is_object()) return Fail(InteractionCode::WrongType, {}, "expected an interaction object");
    const auto version = root.find("schemaVersion");
    if (version == root.end()) return Fail(InteractionCode::MissingField, "schemaVersion", "expected an interaction version");
    if (*version == kInteractionSchemaVersion) return ImportSingleInteraction(source, out);
    if (!version->is_number_integer() || *version != kVariantVersion)
        return Fail(InteractionCode::OutOfRange, "schemaVersion", "unsupported interaction version");
    if (!HasOnly(root, {"schemaVersion", "id", "library", "variants"}))
        return Fail(InteractionCode::UnknownField, {}, "unexpected interaction field");
    if (!HasString(root, "id") || !HasString(root, "library") || !root.contains("variants") ||
        !root["variants"].is_array())
        return Fail(InteractionCode::WrongType, {}, "expected asset id, library and variants");
    const auto& variants = root["variants"];
    if (variants.empty() || variants.size() > kMaximumTakedownRows)
        return Fail(InteractionCode::OutOfRange, "variants", "expected 1 to 64 variants");
    InteractionVariants asset{root["id"].get<std::string>(), root["library"].get<std::string>(), {}};
    asset.variants.reserve(variants.size());
    for (std::size_t i = 0; i < variants.size(); ++i) {
        const auto& value = variants[i];
        const std::string where = "variants[" + std::to_string(i) + "]";
        if (!HasOnly(value, {"pair", "directed"}) || !value.contains("pair"))
            return Fail(InteractionCode::WrongType, where, "expected a variant with a pair");
        InteractionVariant variant;
        auto result = ParseInteractionSet(value["pair"].dump(), variant.pair);
        if (!result.IsValid()) {
            result.field = where + ".pair" + (result.field.empty() ? "" : "." + result.field);
            return result;
        }
        if (value.contains("directed") && !ReadDirected(value["directed"], variant.directed.emplace()))
            return Fail(InteractionCode::WrongType, where + ".directed", "invalid directed settings");
        asset.variants.push_back(std::move(variant));
    }
    if (auto problem = ValidateInteractionVariants(asset); !problem.empty())
        return Fail(InteractionCode::Invalid, "variants", std::move(problem));
    out = std::move(asset);
    return {InteractionCode::Valid, {}, {}};
}

std::string WriteInteractionVariantsJson(const InteractionVariants& asset) {
    if (!ValidateInteractionVariants(asset).empty()) return {};
    Value variants = Value::array();
    for (const auto& variant : asset.variants) {
        Value pair = Value::parse(WriteInteractionSetJson(variant.pair), nullptr, false);
        if (pair.is_discarded()) return {};
        Value row{{"pair", std::move(pair)}};
        if (variant.directed) {
            const auto& d = *variant.directed;
            row["directed"] = {{"initiator", d.initiator}, {"recipient", d.recipient}, {"anchor", AnchorName(d.anchor)},
                               {"distanceTolerance", d.approachDistanceTolerance}, {"angleTolerance", d.approachAngleTolerance},
                               {"completed", WriteExits(d.completed)}, {"interrupted", WriteExits(d.interrupted)}};
        }
        variants.push_back(std::move(row));
    }
    std::string out = Value{{"schemaVersion", kVariantVersion}, {"id", asset.id}, {"library", asset.library},
                            {"variants", std::move(variants)}}.dump(2);
    return out.size() <= kMaximumInteractionFileBytes ? out : std::string{};
}

} // namespace AE::PoseDrive
