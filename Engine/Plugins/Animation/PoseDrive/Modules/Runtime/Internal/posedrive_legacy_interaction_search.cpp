// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "posedrive_takedown_search.h"

#include "posedrive_interaction_search.h"

#include <utility>

namespace AE::PoseDrive {

TakedownSearch SearchTakedown(const std::span<const std::shared_ptr<const TakedownSet>> sets, const PlanarPose& attacker, const PlanarPose& victim,
                              const TraversalNumberFn& graphNumbers) {
    TakedownSearch out;
    // Every row's pair, kept alive by the set that holds it, so a found pair leads back to its row.
    struct Origin final {
        std::shared_ptr<const TakedownSet> set;
        std::size_t row = 0U;
    };
    std::vector<std::shared_ptr<const InteractionSet>> pairs;
    std::vector<Origin> origins;
    for (const std::shared_ptr<const TakedownSet>& set : sets) {
        if (set == nullptr) {
            continue;
        }
        for (std::size_t r = 0U; r < set->rows.size(); ++r) {
            pairs.push_back(std::shared_ptr<const InteractionSet>(set, &set->rows[r].pair));
            origins.push_back(Origin{set, r});
        }
    }
    const PairSearch search = SearchPair(pairs, attacker, victim, /*eitherLeads=*/false, graphNumbers);
    out.missingNumbers = search.missingNumbers;
    out.problem = search.problem;
    for (const PairCandidate& candidate : search.candidates) {
        for (std::size_t i = 0U; i < pairs.size(); ++i) {
            if (pairs[i].get() == candidate.set.get()) {
                out.candidates.push_back(TakedownCandidate{origins[i].set, origins[i].row, candidate.margin});
                break;
            }
        }
    }
    return out;
}

} // namespace AE::PoseDrive
