// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "posedrive_interaction_variants.h"

#include "posedrive_takedown_set.h"

#include <utility>

namespace AE::PoseDrive {
namespace {

InteractionAnchor ConvertAnchor(const AnchorSide anchor) noexcept {
    switch (anchor) {
        case AnchorSide::Between: return InteractionAnchor::Between;
        case AnchorSide::Attacker: return InteractionAnchor::Initiator;
        case AnchorSide::Victim: return InteractionAnchor::Recipient;
    }
    return InteractionAnchor::Between;
}

InteractionExit ConvertExit(Handoff exit) {
    InteractionExitKind kind = InteractionExitKind::Release;
    switch (exit.kind) {
        case HandoffKind::Release: break;
        case HandoffKind::Ragdoll: kind = InteractionExitKind::Ragdoll; break;
        case HandoffKind::Clip: kind = InteractionExitKind::Clip; break;
    }
    return {kind, std::move(exit.clip), exit.blend, exit.impulse};
}

InteractionExits ConvertExits(HandoffPair exits) {
    return {ConvertExit(std::move(exits.attacker)), ConvertExit(std::move(exits.victim))};
}

} // namespace

InteractionResult ImportSingleInteraction(const std::string_view source, InteractionVariants& out) {
    InteractionSet pair;
    const InteractionResult result = ParseInteractionSet(source, pair);
    if (!result.IsValid()) {
        return result;
    }
    InteractionVariants converted{pair.id, std::move(pair.library), {}};
    pair.library.clear();
    converted.variants.push_back({std::move(pair), std::nullopt});
    out = std::move(converted);
    return result;
}

InteractionResult ImportLegacyDirectedInteraction(const std::string_view source, InteractionVariants& out) {
    TakedownSet legacy;
    const InteractionResult result = ParseTakedownSet(source, legacy);
    if (!result.IsValid()) {
        return result;
    }
    InteractionVariants converted{std::move(legacy.id), std::move(legacy.library), {}};
    converted.variants.reserve(legacy.rows.size());
    for (TakedownRow& row : legacy.rows) {
        DirectedInteractionProfile directed{std::move(row.attacker), std::move(row.victim), ConvertAnchor(row.anchor),
                                             row.toleranceGround, row.toleranceTurn, ConvertExits(std::move(row.exit)),
                                             ConvertExits(std::move(row.interrupted))};
        converted.variants.push_back({std::move(row.pair), std::move(directed)});
    }
    out = std::move(converted);
    return result;
}

const InteractionVariant* FindInteractionGraphVariant(const InteractionVariants& asset,
                                                       const std::string_view selection) noexcept {
    const InteractionVariant* ordinary = nullptr;
    std::size_t ordinaryCount = 0U;
    for (const auto& variant : asset.variants) {
        if (!selection.empty()) {
            if (variant.pair.id == selection) {
                return &variant;
            }
        } else if (!variant.directed) {
            ordinary = &variant;
            ++ordinaryCount;
        }
    }
    if (!selection.empty()) {
        return nullptr;
    }
    if (ordinaryCount == 1U) {
        return ordinary;
    }
    return asset.variants.size() == 1U ? &asset.variants.front() : nullptr;
}

std::string SelectRegularInteraction(const InteractionVariants& asset, const std::string_view selection,
                                     InteractionSet& out) {
    const InteractionVariant* selected = nullptr;
    for (const auto& variant : asset.variants) {
        if (variant.directed || (!selection.empty() && variant.pair.id != selection)) {
            continue;
        }
        if (selected != nullptr) {
            return "choose an Interaction variant";
        }
        selected = &variant;
    }
    if (selected == nullptr) {
        return selection.empty() ? "this asset has no ordinary role-play variants"
                                 : "the selected ordinary Interaction variant could not be found";
    }
    InteractionSet view = selected->pair;
    view.id = asset.id;
    view.library = asset.library;
    out = std::move(view);
    return {};
}

} // namespace AE::PoseDrive
