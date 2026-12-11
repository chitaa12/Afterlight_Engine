// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "posedrive_pose_search_fields.h"

#include "posedrive_config.h"
#include "posedrive_native.h"
#include "posedrive_pose_history.h"

namespace AE::PoseDrive {

namespace {

constexpr SearchFieldKind kNumber = SearchFieldKind::Number;
constexpr SearchFieldKind kText = SearchFieldKind::Text;

SearchField Number(const std::string_view name, const std::string_view label, const std::string_view tooltip, const double minimum, const double maximum,
                   const double step, const double value) {
    return SearchField{name, label, tooltip, kNumber, minimum, maximum, step, value};
}

SearchField Parameter(const std::string_view name, const std::string_view label, const std::string_view tooltip) {
    return SearchField{name, label, tooltip, kText, 0.0, 0.0, 0.01, 0.0};
}

std::vector<SearchField> Build() {
    const SearchSettings cache;
    return {
        // Where the poses come from.
        SearchField{"database", "Pose database", "The pose database (an .aeposedb asset) to search. Choose this or a router, not both.", SearchFieldKind::Database},
        SearchField{"router", "Pose router", "Instead of one database: a router (an .aeposerouter asset) that picks the database from the graph's state.", SearchFieldKind::Router},
        Number("router.hold", "Router hold", "How long a change of route must hold before the node follows it (seconds).", 0.0, 10.0, 0.01, 0.15),
        // How it searches.
        Number("searchInterval", "Search interval", "How often a new search is made (seconds).", 0.0, 10.0, 0.01, 0.1),
        Number("candidates", "Candidates", "How many of the best poses are kept to choose from.", 1.0, static_cast<double>(Native::kMaximumNeighbours), 1.0, 4.0),
        Number("neighborhood", "Neighborhood", "How close in time to the playing pose counts as the same place in the clip (seconds).", 0.0, 10.0, 0.01, 0.2),
        Number("minimumImprovement", "Min improvement", "How much better a new pose must be than the playing one to switch to it (0 to 1).", 0.0, 1.0, 0.01, 0.1),
        Number("minimumSwitch", "Min switch time", "The least time between two switches (seconds).", 0.0, 10.0, 0.01, 0.2),
        Number("blend", "Blend", "How long the change to a new pose takes (seconds).", 0.0, 5.0, 0.01, 0.2),
        Number("playbackSpeed", "Playback speed", "How fast the chosen clip plays.", 0.01, 16.0, 0.01, 1.0),
        // Which poses may be used.
        Parameter("requireTags", "Need all tags", "Tags (comma separated) every pose must have."),
        Parameter("requireAnyTags", "Need any tag", "Tags (comma separated) of which a pose must have at least one."),
        Parameter("forbidTags", "Forbid tags", "Tags (comma separated) no pose may have."),
        // Reusing results.
        SearchField{"cache", "Cache results", "Reuse a recent search when the question is the same.", SearchFieldKind::Switch, 0.0, 1.0, 1.0, 1.0},
        Number("cacheCapacity", "Cache size", "How many results are kept.", 0.0, static_cast<double>(SearchSettings::kMaximumCacheCapacity), 1.0, static_cast<double>(cache.cacheCapacity)),
        Number("cacheMaxAgeFrames", "Cache age", "How many frames a result stays valid (cache age).", 0.0, static_cast<double>(SearchSettings::kMaximumCacheAgeFrames), 1.0,
               static_cast<double>(cache.cacheMaxAgeFrames)),
        // What the player asks for.
        Parameter("predict.velocity", "Predict velocity", "The Vector3 graph parameter with the velocity the player asks for (x and z). Fills the trajectory channels nobody bound."),
        Parameter("predict.current", "Predict current", "The Vector3 graph parameter with the velocity now."),
        Parameter("predict.facing", "Predict facing", "The Vector3 graph parameter with the way the character should face."),
        Number("predict.halflife", "Predict half-life", "How quickly the predicted path follows the asked velocity (half-life, seconds).", 0.0, 5.0, 0.01, 0.3),
        Parameter("path.position", "Path position", "The Vector3 graph parameter with the character's world position (with the target, instead of a velocity)."),
        Parameter("path.target", "Path target", "The Vector3 graph parameter with the place to go."),
        Parameter("path.heading", "Path heading", "The number graph parameter with the character's yaw in radians."),
        Number("path.speed", "Path speed", "How fast the character goes to the target (m/s).", 0.0, 100.0, 0.1, 1.5),
        Number("path.arrivalRadius", "Path arrival", "How near the target counts as arriving, slowing down (m).", 0.0, 100.0, 0.05, 0.5),
        Number("path.stopRadius", "Path stop", "How near the target counts as stopped (m).", 0.0, 10.0, 0.01, 0.05),
        // Movement categories.
        Parameter("movement.velocity", "Move velocity", "The Vector3 graph parameter whose speed and direction choose the movement category."),
        Number("movement.speedMargin", "Move speed gap", "How far past a category's speed range still belongs to it.", 0.0, 5.0, 0.01, 0.1),
        Number("movement.directionMargin", "Move angle gap", "How far past a category's direction range still belongs to it (degrees).", 0.0, 90.0, 1.0, 10.0),
        Number("movement.parameterMargin", "Move number gap", "How far past a category's graph-number range still belongs to it.", 0.0, 100.0, 0.01, 0.0),
        // The surroundings.
        Parameter("probe.position", "Probe position", "The Vector3 graph parameter with the character's feet in world space: rays measure the surroundings from it."),
        Parameter("probe.heading", "Probe heading", "The number graph parameter with the way the character faces (yaw in radians)."),
        SearchField{"environment.profile", "Env profile", "An environment profile (an .aeenvironment asset) that gives every probe and obstacle-shape distance.", SearchFieldKind::EnvironmentProfile},
        // Where the character was.
        Parameter("history.position", "History position", "The Vector3 graph parameter with the character's world position: its path is recorded and read back."),
        Parameter("history.heading", "History heading", "The number graph parameter with the character's yaw in radians."),
        Number("history.seconds", "History length", "How much of the past is kept (seconds).", 0.1, static_cast<double>(kMaximumHistorySeconds), 0.1, static_cast<double>(kDefaultHistorySeconds)),
        // Traversal is an optional capability of the single Pose Search node, not a second node type.
        SearchField{"traversal.only", "Traversal only", "When enabled, only poses selected by the configured traversal rules are eligible. Leave off for ordinary locomotion search.", SearchFieldKind::Switch, 0.0, 1.0, 1.0, 0.0},
        // Traversal.
        SearchField{"traversal.rules", "Traversal rules", "A set of traversal rules (an .aetraversal asset): the search is limited to the clips that serve the rule the surroundings fit. Needs the probe position.",
                    SearchFieldKind::TraversalRules},
        Parameter("traversal.request", "Traversal ask", "The number graph parameter that asks for a traversal (above 0.5). Empty: one is on whenever a rule fits."),
    };
}

} // namespace

const std::vector<SearchField>& PoseSearchFields() {
    static const std::vector<SearchField> fields = Build();
    return fields;
}

} // namespace AE::PoseDrive
