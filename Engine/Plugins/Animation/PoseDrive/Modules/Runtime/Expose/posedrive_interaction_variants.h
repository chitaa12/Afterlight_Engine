// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include "posedrive_interaction_set.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace AE::PoseDrive {

enum class InteractionAnchor : std::uint8_t { Between, Initiator, Recipient };
enum class InteractionExitKind : std::uint8_t { Release, Ragdoll, Clip };

struct InteractionExit final {
    InteractionExitKind kind = InteractionExitKind::Release;
    std::string clip;
    float blendSeconds = 0.25F;
    Math::Vector3 impulse;
    [[nodiscard]] bool operator==(const InteractionExit&) const noexcept = default;
};

struct InteractionExits final {
    InteractionExit initiator;
    InteractionExit recipient;
    [[nodiscard]] bool operator==(const InteractionExits&) const noexcept = default;
};

struct DirectedInteractionProfile final {
    std::string initiator;
    std::string recipient;
    InteractionAnchor anchor = InteractionAnchor::Between;
    float approachDistanceTolerance = 0.35F;
    float approachAngleTolerance = 0.6F;
    InteractionExits completed;
    InteractionExits interrupted;
    [[nodiscard]] bool operator==(const DirectedInteractionProfile&) const noexcept = default;
};

struct InteractionVariant final {
    InteractionSet pair;
    std::optional<DirectedInteractionProfile> directed;
    [[nodiscard]] bool operator==(const InteractionVariant&) const noexcept = default;
};

struct InteractionVariants final {
    std::string id;
    std::string library;
    std::vector<InteractionVariant> variants;
    [[nodiscard]] bool operator==(const InteractionVariants&) const noexcept = default;
};

/// Check the versioned asset without changing it. Returns an empty string on success.
[[nodiscard]] std::string ValidateInteractionVariants(const InteractionVariants& asset);
/// Read v2 assets, or ingest the original single-interaction payload when version is 1.
[[nodiscard]] InteractionResult ParseInteractionVariants(std::string_view source, InteractionVariants& out);
/// Write a validated v2 asset. Returns an empty string if it is invalid or too large.
[[nodiscard]] std::string WriteInteractionVariantsJson(const InteractionVariants& asset);

/// Resolve an ordinary role-play variant and project the asset id and library into it.
/// An empty selection is only unambiguous when there is exactly one ordinary variant.
/// Graph selection preserves the old implicit ordinary variant when one exists. With no ordinary variant, a single
/// directed variant can be implicit. Explicit IDs can address either kind. The returned pointer belongs to the asset.
[[nodiscard]] const InteractionVariant* FindInteractionGraphVariant(const InteractionVariants& asset,
                                                                      std::string_view selection) noexcept;

[[nodiscard]] std::string SelectRegularInteraction(const InteractionVariants& asset, std::string_view selection,
                                                   InteractionSet& out);

struct TakedownSet;
/// Adapt directed variants to the compatibility session implementation. There is one session owner.
/// A same-ID canonical asset owns the binding, even if it has no directed variants. Fall back only without it.
[[nodiscard]] std::shared_ptr<const TakedownSet> ResolveDirectedInteractionAsset(
    const InteractionVariants* canonical, std::shared_ptr<const TakedownSet> legacy);

[[nodiscard]] bool ProjectDirectedInteractions(const InteractionVariants& asset, TakedownSet& playback);

/// Read the old single-interaction file into one variant. Does not write or modify the source.
[[nodiscard]] InteractionResult ImportSingleInteraction(std::string_view source, InteractionVariants& out);
/// Read the old directed-interaction file into variants. Does not write or modify the source.
[[nodiscard]] InteractionResult ImportLegacyDirectedInteraction(std::string_view source, InteractionVariants& out);

} // namespace AE::PoseDrive
