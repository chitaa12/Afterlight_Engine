// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "posedrive_pose_search_node.h"

#include "posedrive_router.h"

#include "posedrive_environment.h"
#include "posedrive_pose_history.h"
#include "posedrive_traversal_search.h"
#include "posedrive_movement.h"
#include "posedrive_trajectory.h"

#include <algorithm>
#include <cstdlib>
#include <array>
#include <cmath>
#include <cstdio>
#include <deque>
#include <optional>
#include <unordered_set>

namespace AE::PoseDrive {

namespace {

constexpr std::string_view kBindPrefix = "bind.";
constexpr std::string_view kCategoryPrefix = "category.";

/// A node's settings, read from its parameter bag.
struct Settings final {
    std::string database;
    /// Instead of one database: the router that picks the database from the graph's state, and how long a change of
    /// route must hold before the node follows it.
    std::string router;
    float routerHold = 0.15F;
    float searchInterval = 0.1F;
    float minimumImprovement = 0.1F;
    float minimumSwitch = 0.2F;
    float neighborhood = 0.2F;
    std::uint32_t candidates = 4U;
    float blend = 0.2F;
    float playbackSpeed = 1.0F;
    std::string requireTags;
    std::string requireAnyTags;
    std::string forbidTags;
    bool cache = true;
    std::uint32_t cacheCapacity = 0U;
    std::uint32_t cacheMaxAgeFrames = 0U;
    /// Channel id to the graph parameter that feeds it.
    std::vector<std::pair<std::string, std::string>> bindings;
    /// The graph's Vector3 parameters that say what the player asks for (x and z, in the character's frame). With
    /// `predictVelocity` set, trajectory channels nobody bound are filled from the predicted path.
    std::string predictVelocity;
    /// Instead of a velocity parameter, a place to go: the graph's Vector3 parameters of the character's world
    /// position and of the target (x, z), and optionally a number parameter with its yaw in radians.
    std::string pathPosition;
    std::string pathTarget;
    std::string pathHeading;
    float pathSpeed = 1.5F;
    float pathArrival = 0.5F;
    float pathStop = 0.05F;
    std::string predictCurrent;
    std::string predictFacing;
    float predictHalflife = 0.3F;
    /// Movement categories (data): with any, each search is limited to the poses tagged for the category the wanted
    /// velocity falls in. `movementVelocity` names the Vector3 parameter (it falls back to `predictVelocity`).
    MovementSelector movement;
    std::string movementVelocity;
    float movementSpeedMargin = 0.1F;
    float movementDirectionMargin = 10.0F;
    float movementParameterMargin = 0.0F;
    /// Where the character stands (a Vector3 parameter, world space, its feet) and which way it faces (a number
    /// parameter, yaw in radians): with them, rays measure the surroundings and categories can read `env.*` numbers.
    std::string probePosition;
    std::string probeHeading;
    std::uint32_t probeLayerMask = 0xFFFFFFFFU;
    ProbeSettings probe;
    /// Where the character was: with `historyPosition` (a Vector3 parameter, world) the node records its path and reads
    /// the past offsets of unbound trajectory and root-velocity channels from it. `historyHeading` is a number parameter.
    std::string historyPosition;
    std::string historyHeading;
    float historySeconds = kDefaultHistorySeconds;
    /// Traversal: the rule set (by id) that limits the search to the clips that serve the rule the surroundings fit, and
    /// the number parameter that asks for one (above 0.5; none: a traversal is on whenever a rule fits). The shape
    /// settings are how far and how tall the rays look. It needs `probe.position`.
    std::string traversalRules;
    std::string traversalRequest;
    /// The node searches only while a traversal is on; otherwise it plays nothing.
    bool traversalOnly = false;
    ShapeSettings shape;
};

[[nodiscard]] bool InRange(const float value, const float low, const float high) noexcept {
    return std::isfinite(value) && value >= low && value <= high;
}

/// The movement settings against the categories in force (the node's own plus the database's). `final`: a database is
/// known, so "no category at all" is a problem too.
[[nodiscard]] std::string CheckMovement(const Settings& settings, const MovementSelector& movement, const bool final) {
    const bool path = !settings.pathTarget.empty();
    const bool categories = !movement.Categories().empty();
    if (categories && movement.UsesVelocity() && settings.movementVelocity.empty() && settings.predictVelocity.empty() && !path) {
        return "movement categories with a speed or direction need \"movement.velocity\" (or \"predict.velocity\" or \"path.target\")";
    }
    if (categories && !settings.requireAnyTags.empty()) {
        return "movement categories choose the tags to require; do not also set \"requireAnyTags\"";
    }
    for (const MovementCategory& category : movement.Categories()) {
        for (const MovementCondition& condition : category.conditions) {
            if (condition.parameter.rfind("env.", 0U) != 0U) {
                continue;
            }
            if (!IsEnvironmentName(condition.parameter)) {
                return "the category \"" + category.id + "\": there is no environment number \"" + condition.parameter + "\"";
            }
            if (settings.probePosition.empty()) {
                return "the category \"" + category.id + "\" reads \"" + condition.parameter + "\", which needs \"probe.position\"";
            }
        }
    }
    if (final && !categories && !settings.movementVelocity.empty()) {
        return "\"movement.velocity\" needs at least one category, in the node (\"category.<id>\") or in the database";
    }
    return {};
}

/// Settings whose text names a graph parameter or an asset: left empty, the setting is not used (the editor shows every
/// one of them, empty until the author fills it in).
[[nodiscard]] bool EmptyMeansUnused(const std::string& name) {
    static const std::unordered_set<std::string> names{
        "predict.velocity", "predict.current", "predict.facing", "path.position",   "path.target",       "path.heading",
        "probe.position",   "probe.heading",   "history.position", "history.heading", "movement.velocity", "traversal.rules",
        "traversal.request"};
    return names.contains(name);
}

/// Reads `node`'s parameters. Returns a problem, or empty on success.
[[nodiscard]] std::string ReadSettings(const std::vector<NodeSetting>& nodeSettings, const SearchSettings& defaults, Settings& out) {
    Settings settings;
    settings.cacheCapacity = defaults.cacheCapacity;
    settings.cacheMaxAgeFrames = defaults.cacheMaxAgeFrames;
    for (const NodeSetting& parameter : nodeSettings) {
        const std::string& name = parameter.name;
        const bool isText = parameter.kind == SettingKind::Text;
        const bool isBool = parameter.kind == SettingKind::Bool;
        if (isText && parameter.text.empty() && EmptyMeansUnused(name)) {
            continue;
        }
        const auto needText = [&]() { return isText ? std::string{} : "\"" + name + "\" is text"; };
        const auto needFloat = [&](const float low, const float high) -> std::string {
            if (parameter.kind != SettingKind::Float) {
                return "\"" + name + "\" is a number";
            }
            return InRange(parameter.value, low, high) ? std::string{} : "\"" + name + "\" is outside " + std::to_string(low) + " to " + std::to_string(high);
        };
        std::string problem;
        if (name == "database") {
            problem = needText();
            settings.database = parameter.text;
        } else if (name == "router") {
            problem = needText();
            settings.router = parameter.text;
        } else if (name == "router.hold") {
            problem = needFloat(0.0F, 10.0F);
            settings.routerHold = parameter.value;
        } else if (name == "searchInterval") {
            problem = needFloat(0.0F, 10.0F);
            settings.searchInterval = parameter.value;
        } else if (name == "minimumImprovement") {
            problem = needFloat(0.0F, 1.0F);
            settings.minimumImprovement = parameter.value;
        } else if (name == "minimumSwitch") {
            problem = needFloat(0.0F, 10.0F);
            settings.minimumSwitch = parameter.value;
        } else if (name == "neighborhood") {
            problem = needFloat(0.0F, 10.0F);
            settings.neighborhood = parameter.value;
        } else if (name == "candidates") {
            problem = needFloat(1.0F, static_cast<float>(Native::kMaximumNeighbours));
            settings.candidates = static_cast<std::uint32_t>(std::lround(parameter.value));
        } else if (name == "blend") {
            problem = needFloat(0.0F, 5.0F);
            settings.blend = parameter.value;
        } else if (name == "playbackSpeed") {
            problem = needFloat(0.01F, 16.0F);
            settings.playbackSpeed = parameter.value;
        } else if (name == "requireTags") {
            problem = needText();
            settings.requireTags = parameter.text;
        } else if (name == "requireAnyTags") {
            problem = needText();
            settings.requireAnyTags = parameter.text;
        } else if (name == "forbidTags") {
            problem = needText();
            settings.forbidTags = parameter.text;
        } else if (name == "cache") {
            problem = isBool ? std::string{} : "\"" + name + "\" is a switch";
            settings.cache = parameter.value >= 0.5F;
        } else if (name == "cacheCapacity") {
            problem = needFloat(0.0F, static_cast<float>(SearchSettings::kMaximumCacheCapacity));
            settings.cacheCapacity = static_cast<std::uint32_t>(std::lround(parameter.value));
        } else if (name == "cacheMaxAgeFrames") {
            problem = needFloat(0.0F, static_cast<float>(SearchSettings::kMaximumCacheAgeFrames));
            settings.cacheMaxAgeFrames = static_cast<std::uint32_t>(std::lround(parameter.value));
        } else if (name == "predict.velocity" || name == "predict.current" || name == "predict.facing") {
            problem = needText();
            (name == "predict.velocity" ? settings.predictVelocity : name == "predict.current" ? settings.predictCurrent : settings.predictFacing) =
                parameter.text;
        } else if (name == "predict.halflife") {
            problem = needFloat(0.0F, 5.0F);
            settings.predictHalflife = parameter.value;
        } else if (name == "path.position" || name == "path.target" || name == "path.heading") {
            problem = needText();
            (name == "path.position" ? settings.pathPosition : name == "path.target" ? settings.pathTarget : settings.pathHeading) =
                parameter.text;
        } else if (name == "probe.position" || name == "probe.heading") {
            problem = needText();
            (name == "probe.position" ? settings.probePosition : settings.probeHeading) = parameter.text;
        } else if (name == "history.position" || name == "history.heading") {
            problem = needText();
            (name == "history.position" ? settings.historyPosition : settings.historyHeading) = parameter.text;
        } else if (name == "history.seconds") {
            problem = needFloat(0.1F, kMaximumHistorySeconds);
            settings.historySeconds = parameter.value;
        } else if (name == "traversal.rules" || name == "traversal.request") {
            problem = needText();
            (name == "traversal.rules" ? settings.traversalRules : settings.traversalRequest) = parameter.text;
        } else if (name == "traversal.only") {
            problem = isBool ? std::string{} : "\"" + name + "\" is a switch";
            settings.traversalOnly = parameter.value >= 0.5F;
        } else if (name == "shape.faceRange") {
            problem = needFloat(0.1F, 20.0F);
            settings.shape.faceRange = parameter.value;
        } else if (name == "shape.maxHeight") {
            problem = needFloat(0.1F, 20.0F);
            settings.shape.maxHeight = parameter.value;
        } else if (name == "shape.maxDepth") {
            problem = needFloat(0.1F, 20.0F);
            settings.shape.maxDepth = parameter.value;
        } else if (name == "shape.gapRange") {
            problem = needFloat(0.1F, 40.0F);
            settings.shape.gapRange = parameter.value;
        } else if (name == "shape.maxWidth") {
            problem = needFloat(0.1F, 50.0F);
            settings.shape.maxWidth = parameter.value;
        } else if (name == "shape.step") {
            problem = needFloat(0.02F, 1.0F);
            settings.shape.step = parameter.value;
        } else if (name == "shape.topTolerance") {
            problem = needFloat(0.01F, 2.0F);
            settings.shape.topTolerance = parameter.value;
        } else if (name == "shape.landingRange") {
            problem = needFloat(0.1F, 50.0F);
            settings.shape.landingRange = parameter.value;
        } else if (name == "shape.levelTolerance") {
            problem = needFloat(0.01F, 2.0F);
            settings.shape.levelTolerance = parameter.value;
        } else if (name == "shape.clearanceRange") {
            problem = needFloat(0.1F, 50.0F);
            settings.shape.clearanceRange = parameter.value;
        } else if (name == "shape.gapDepthRange") {
            problem = needFloat(0.1F, 100.0F);
            settings.shape.gapDepthRange = parameter.value;
        } else if (name == "shape.gapMinimumDrop") {
            problem = needFloat(0.01F, 10.0F);
            settings.shape.gapMinimumDrop = parameter.value;
        } else if (name == "shape.stepUp") {
            problem = needFloat(0.0F, 5.0F);
            settings.shape.stepUp = parameter.value;
        } else if (name == "shape.faceHeights") {
            problem = needText();
            if (problem.empty()) {
                std::vector<float> heights;
                std::string rest = parameter.text;
                for (std::size_t at = 0U; at <= rest.size();) {
                    const std::size_t end = std::min(rest.find(',', at), rest.size());
                    const std::string item = rest.substr(at, end - at);
                    char* stop = nullptr;
                    const float value = std::strtof(item.c_str(), &stop);
                    if (item.empty() || stop != item.c_str() + item.size()) {
                        problem = "\"shape.faceHeights\" is a comma separated list of heights in metres";
                        break;
                    }
                    heights.push_back(value);
                    at = end + 1U;
                }
                if (problem.empty()) {
                    settings.shape.faceHeights = std::move(heights);
                }
            }
        } else if (name == "probe.layerMask") {
            problem = needFloat(0.0F, 4294967040.0F);
            settings.probeLayerMask = static_cast<std::uint32_t>(parameter.value);
        } else if (name == "probe.stepUp") {
            problem = needFloat(0.0F, 2.0F);
            settings.probe.stepUp = parameter.value;
        } else if (name == "probe.groundRange") {
            problem = needFloat(0.1F, 50.0F);
            settings.probe.groundRange = parameter.value;
        } else if (name == "probe.waistHeight") {
            problem = needFloat(0.05F, 3.0F);
            settings.probe.waistHeight = parameter.value;
        } else if (name == "probe.wallRange") {
            problem = needFloat(0.1F, 20.0F);
            settings.probe.wallRange = parameter.value;
        } else if (name == "probe.maxObstacleHeight") {
            problem = needFloat(0.1F, 10.0F);
            settings.probe.maxObstacleHeight = parameter.value;
        } else if (name == "probe.ceilingRange") {
            problem = needFloat(0.1F, 20.0F);
            settings.probe.ceilingRange = parameter.value;
        } else if (name == "probe.ledgeDistance") {
            problem = needFloat(0.05F, 5.0F);
            settings.probe.ledgeDistance = parameter.value;
        } else if (name == "probe.sideRange") {
            problem = needFloat(0.1F, 20.0F);
            settings.probe.sideRange = parameter.value;
        } else if (name == "probe.ledgeRange") {
            problem = needFloat(0.1F, 50.0F);
            settings.probe.ledgeRange = parameter.value;
        } else if (name == "path.speed") {
            problem = needFloat(0.0F, 100.0F);
            settings.pathSpeed = parameter.value;
        } else if (name == "path.arrivalRadius") {
            problem = needFloat(0.0F, 100.0F);
            settings.pathArrival = parameter.value;
        } else if (name == "path.stopRadius") {
            problem = needFloat(0.0F, 10.0F);
            settings.pathStop = parameter.value;
        } else if (name == "movement.velocity") {
            problem = needText();
            settings.movementVelocity = parameter.text;
        } else if (name == "movement.speedMargin") {
            problem = needFloat(0.0F, 5.0F);
            settings.movementSpeedMargin = parameter.value;
        } else if (name == "movement.directionMargin") {
            problem = needFloat(0.0F, 90.0F);
            settings.movementDirectionMargin = parameter.value;
        } else if (name == "movement.parameterMargin") {
            problem = needFloat(0.0F, 100.0F);
            settings.movementParameterMargin = parameter.value;
        } else if (name.rfind(kCategoryPrefix, 0U) == 0U && name.size() > kCategoryPrefix.size()) {
            problem = needText();
            if (problem.empty()) {
                MovementParseResult parsed = ParseMovementCategory(name.substr(kCategoryPrefix.size()), parameter.text);
                problem = parsed.problem;
                if (problem.empty()) {
                    static_cast<void>(settings.movement.Add(std::move(parsed.category), problem));
                }
            }
        } else if (name.rfind(kBindPrefix, 0U) == 0U && name.size() > kBindPrefix.size()) {
            problem = needText();
            if (problem.empty() && parameter.text.empty()) {
                problem = "\"" + name + "\" names no parameter";
            }
            settings.bindings.emplace_back(name.substr(kBindPrefix.size()), parameter.text);
        } else {
            problem = "there is no setting named \"" + name + "\"";
        }
        if (!problem.empty()) {
            return problem;
        }
    }
    if (settings.database.empty() == settings.router.empty()) {
        return "the node needs a \"database\" or a \"router\" setting, and not both";
    }
    const bool path = !settings.pathTarget.empty();
    if (path != !settings.pathPosition.empty()) {
        return "\"path.position\" and \"path.target\" go together";
    }
    if (!path && !settings.pathHeading.empty()) {
        return "\"path.heading\" needs \"path.target\"";
    }
    if (path && !settings.predictVelocity.empty()) {
        return "\"path.target\" and \"predict.velocity\" both say where the character is going; use one";
    }
    if (settings.predictVelocity.empty() && !path && (!settings.predictCurrent.empty() || !settings.predictFacing.empty())) {
        return "\"predict.current\" and \"predict.facing\" need \"predict.velocity\" or \"path.target\"";
    }
    if (settings.probePosition.empty() && !settings.probeHeading.empty()) {
        return "\"probe.heading\" needs \"probe.position\"";
    }
    if (settings.traversalOnly && settings.traversalRules.empty()) {
        return "\"traversal.only\" needs \"traversal.rules\"";
    }
    if (settings.traversalRules.empty() && !settings.traversalRequest.empty()) {
        return "\"traversal.request\" needs \"traversal.rules\"";
    }
    if (!settings.traversalRules.empty() && settings.probePosition.empty()) {
        return "\"traversal.rules\" needs \"probe.position\": the shape ahead is measured with rays";
    }
    if (std::string problem = ValidateShapeSettings(settings.shape); !problem.empty()) {
        return problem;
    }
    if (settings.historyPosition.empty() && !settings.historyHeading.empty()) {
        return "\"history.heading\" needs \"history.position\"";
    }
    // The node's own categories are checked now; the database's (and "needs at least one") once a database is known.
    if (std::string problem = CheckMovement(settings, settings.movement, false); !problem.empty()) {
        return problem;
    }
    out = std::move(settings);
    return {};
}

/// Splits "a, b,c" into names.
[[nodiscard]] std::vector<std::string> SplitNames(const std::string& text) {
    std::vector<std::string> names;
    std::string current;
    const auto flush = [&]() {
        const auto first = current.find_first_not_of(" \t");
        if (first != std::string::npos) {
            names.push_back(current.substr(first, current.find_last_not_of(" \t") - first + 1U));
        }
        current.clear();
    };
    for (const char c : text) {
        if (c == ',') {
            flush();
        } else {
            current.push_back(c);
        }
    }
    flush();
    return names;
}

/// A tag list as a mask over the schema's tags. A problem when a name is not one of them.
[[nodiscard]] std::string TagMask(const std::string& text, const PoseSchema& schema, std::uint32_t& mask) {
    mask = 0U;
    for (const std::string& name : SplitNames(text)) {
        const auto found = std::find(schema.tags.begin(), schema.tags.end(), name);
        if (found == schema.tags.end()) {
            return "the schema has no tag \"" + name + "\"";
        }
        mask |= 1U << static_cast<std::uint32_t>(found - schema.tags.begin());
    }
    return {};
}

/// The categories a search with this database uses: the node's own, then the database's that the node does not name.
[[nodiscard]] MovementSelector EffectiveMovement(const Settings& settings, const LibraryEntry& entry) {
    MovementSelector movement = settings.movement;
    for (const MovementCategory& category : entry.categories) {
        std::string ignored;
        static_cast<void>(movement.Add(category, ignored));   // a duplicate id: the node's own category wins
    }
    return movement;
}

/// Settings against what a database offers: tags and bindings must exist.
[[nodiscard]] std::string CheckAgainst(const Settings& settings, const LibraryEntry& entry) {
    const PoseSchema& schema = entry.database->Schema();
    std::uint32_t mask = 0U;
    for (const std::string* tags : {&settings.requireTags, &settings.requireAnyTags, &settings.forbidTags}) {
        if (std::string problem = TagMask(*tags, schema, mask); !problem.empty()) {
            return problem;
        }
    }
    const MovementSelector movement = EffectiveMovement(settings, entry);
    if (std::string problem = CheckMovement(settings, movement, true); !problem.empty()) {
        return problem;
    }
    for (const MovementCategory& category : movement.Categories()) {
        if (category.tags.empty()) {
            return "the category \"" + category.id + "\" names no tags";
        }
        for (const std::string& tag : category.tags) {
            if (std::find(schema.tags.begin(), schema.tags.end(), tag) == schema.tags.end()) {
                return "the category \"" + category.id + "\": the schema has no tag \"" + tag + "\"";
            }
        }
    }
    for (std::size_t clip = 0U; clip < entry.clipRequirements.size(); ++clip) {
        for (const MovementCondition& condition : entry.clipRequirements[clip]) {
            if (condition.parameter.rfind("env.", 0U) != 0U) {
                continue;
            }
            const std::string& clipId = entry.database->Clips()[clip].id;
            if (!IsEnvironmentName(condition.parameter)) {
                return "the clip \"" + clipId + "\" requires \"" + condition.parameter + "\", which is not an environment number";
            }
            if (settings.probePosition.empty()) {
                return "the clip \"" + clipId + "\" requires \"" + condition.parameter + "\": the node needs \"probe.position\"";
            }
        }
    }
    for (const auto& [channel, parameter] : settings.bindings) {
        const bool exists = std::any_of(schema.channels.begin(), schema.channels.end(),
                                        [&](const FeatureChannel& c) { return c.id == channel; });
        if (!exists) {
            return "the schema has no channel \"" + channel + "\" to bind";
        }
        const auto found = std::find_if(schema.channels.begin(), schema.channels.end(),
                                        [&](const FeatureChannel& c) { return c.id == channel; });
        if (ChannelKindDimensions(found->kind) > 3U) {
            return "the channel \"" + channel + "\" holds more than a Vector3 can say; leave it unbound to keep the playing pose";
        }
        (void)parameter;
    }
    return {};
}

class Instance final : public PoseSearchNode {
public:
    Instance(std::shared_ptr<PoseDatabaseLibrary> library, std::shared_ptr<RouterLibrary> routers,
             std::shared_ptr<TraversalLibrary> traversals, SearchSettings defaults, Settings settings)
        : m_library(std::move(library)), m_routers(std::move(routers)), m_traversals(std::move(traversals)), m_settings(std::move(settings)),
          m_cache(MakeCacheSettings(m_settings, defaults)) {}

    [[nodiscard]] std::unique_ptr<PoseSearchNode> Clone() const override {
        auto copy = std::make_unique<Instance>(*this);
        copy->m_trace.reset();
        return copy;
    }

    [[nodiscard]] const PoseSearchDecision& LastDecision() const noexcept override {
        return m_decision;
    }
    void SetTraceCapture(const bool enabled) override {
        if (enabled && !m_trace) {
            m_trace = std::make_shared<TraceBuffer>();
        } else if (!enabled) {
            m_trace.reset();
        }
    }
    [[nodiscard]] const PoseSearchTraceFrame* LastTraceFrame() const noexcept override {
        return m_trace && !m_trace->frames.empty() ? &m_trace->frames.back() : nullptr;
    }

    [[nodiscard]] PoseSearchTraceSnapshot TraceSnapshot() const override {
        if (!m_trace) {
            return {};
        }
        return {std::vector<PoseSearchTraceFrame>(m_trace->frames.begin(), m_trace->frames.end()), m_trace->dropped};
    }
    [[nodiscard]] std::uint64_t Searches() const noexcept override {
        return m_searches;
    }
    [[nodiscard]] std::uint64_t CacheHits() const noexcept override {
        return m_cache.Hits();
    }
    [[nodiscard]] std::string DatabaseName() const override {
        return m_databaseName;
    }
    [[nodiscard]] std::string MovementCategoryId() const override {
        return m_category >= 0 ? m_movement.Categories()[static_cast<std::size_t>(m_category)].id : std::string{};
    }

    [[nodiscard]] std::string Explain() const override {
        if (m_decision.reason == PoseSearchReason::None) {
            return {};
        }
        std::string text{PoseSearchReasonName(m_decision.reason)};
        if (m_decision.row >= 0) {
            char buffer[160];
            std::snprintf(buffer, sizeof(buffer), ": %s at %.3f s", m_decision.clipId.c_str(), static_cast<double>(m_decision.timeSeconds));
            text += buffer;
        }
        if (m_decision.candidateCost >= 0.0F) {
            char buffer[96];
            std::snprintf(buffer, sizeof(buffer), " (candidate %.4f", static_cast<double>(m_decision.candidateCost));
            text += buffer;
            if (m_decision.currentCost >= 0.0F) {
                std::snprintf(buffer, sizeof(buffer), ", playing %.4f", static_cast<double>(m_decision.currentCost));
                text += buffer;
            }
            text += ")";
        }
        if (!m_decision.message.empty()) {
            text += " - " + m_decision.message;
        }
        return text;
    }

    [[nodiscard]] std::optional<Playback> Step(const StepInput& context) override {
        ++m_frame;
        if (m_trace) {
            m_trace->requestedDatabase.clear();
            m_trace->playingClip = context.playing ? context.playingClip : 0U;
            m_trace->playingTimeSeconds = context.playing ? context.playingTimeSeconds : 0.0;
        }
        m_sinceSearch += context.deltaSeconds;
        m_sinceSwitch += context.deltaSeconds;
        RecordHistory(context);

        std::string route;
        m_route.clear();
        if (!m_settings.router.empty()) {
            const std::shared_ptr<const Router> router = m_routers != nullptr ? m_routers->Find(m_settings.router) : nullptr;
            if (router == nullptr) {
                Decide(PoseSearchReason::NoDatabase, "the router \"" + m_settings.router + "\" is not loaded");
                return std::nullopt;
            }
            const RouterMatch match = EvaluateRouter(*router, context.numberParameter, m_routers->Lookup());
            if (!match.Found()) {
                std::string why = "no row of the router \"" + m_settings.router + "\" holds";
                if (!match.missingInputs.empty()) {
                    why += "; missing input";
                    for (const std::string& name : match.missingInputs) {
                        why += " \"" + name + "\"";
                    }
                }
                if (!match.problem.empty()) {
                    why += "; " + match.problem;
                }
                m_route.clear();
                Decide(PoseSearchReason::NoRoute, std::move(why));
                return std::nullopt;
            }
            route = match.path.back() + "/" + match.routeId;
            m_route = route;
            if (m_trace) {
                m_trace->requestedDatabase = match.database;
            }
            if (match.database != m_databaseName && !m_databaseName.empty()) {
                // A new route has to hold for a moment before the node follows it, so an input hovering at a
                // boundary does not make it hop between databases.
                if (match.database != m_pendingDatabase) {
                    m_pendingDatabase = match.database;
                    m_pendingSeconds = 0.0F;
                }
                m_pendingSeconds += context.deltaSeconds;
                if (m_pendingSeconds >= m_settings.routerHold) {
                    m_databaseName = match.database;
                    m_activeRoute = m_route;
                    m_routeChanged = true;
                }
            } else if (m_databaseName.empty()) {
                m_databaseName = match.database;
                m_activeRoute = m_route;
            } else {
                m_pendingDatabase.clear();
                if (m_activeRoute != m_route) {
                    m_activeRoute = m_route;
                }
            }
        } else {
            m_databaseName = m_settings.database;
            if (m_trace) {
                m_trace->requestedDatabase = m_databaseName;
            }
        }

        const std::shared_ptr<const LibraryEntry> entry = m_library->Find(m_databaseName);
        if (entry == nullptr) {
            Decide(PoseSearchReason::NoDatabase, "the database \"" + m_databaseName + "\" is not loaded");
            return std::nullopt;
        }
        if (entry != m_entry) {
            m_entry = entry;
            m_chosenClip = -1;
            m_cache.Clear();
            m_sinceSearch = m_settings.searchInterval;   // search at once against the new database
            if (std::string problem = Prepare(*entry); !problem.empty()) {
                m_prepared = false;
                Decide(PoseSearchReason::InvalidSettings, problem);
                return std::nullopt;
            }
            m_prepared = true;
        }
        if (!m_prepared) {
            return std::nullopt;
        }

        const PoseDatabase& database = *entry->database;
        // What is playing, as a row of this database (if it is one of its clips).
        std::int32_t playingClip = -1;
        std::int64_t playingRow = -1;
        // The playing time in the timeline of the database clip's rows (a time-warped copy is stretched).
        double playingRowTime = context.playingTimeSeconds;
        bool clipEnded = false;
        if (context.playing) {
            // Time-warped copies share their clip's asset; the copy this node chose last is the one playing.
            playingClip = m_chosenClip >= 0 && static_cast<std::size_t>(m_chosenClip) < entry->clipGuids.size() &&
                                  entry->clipGuids[static_cast<std::size_t>(m_chosenClip)] == context.playingClip
                              ? m_chosenClip
                              : entry->ClipOf(context.playingClip);
            if (playingClip >= 0) {
                const std::uint32_t clip = static_cast<std::uint32_t>(playingClip);
                playingRowTime = context.playingTimeSeconds / static_cast<double>(database.Clips()[clip].speed);
                playingRow = entry->NearestRow(clip, playingRowTime);
                if (playingRow >= 0 && !database.Clips()[clip].looping) {
                    const double lastTime = static_cast<double>(database.Sample(entry->clipEndRow[clip] - 1U).time);
                    clipEnded = playingRowTime > lastTime + 1.0 / static_cast<double>(database.Schema().sampleRate);
                }
            }
        }
        const bool mustSearch = !context.playing || playingRow < 0 || clipEnded;
        if (!mustSearch && m_sinceSearch < m_settings.searchInterval) {
            return std::nullopt;
        }
        m_sinceSearch = 0.0F;
        ++m_searches;

        // The query: the playing pose's own values, overridden where the graph supplies some.
        std::vector<float> query(database.Dimensions(), 0.0F);
        if (playingRow >= 0) {
            if (!database.ReadRow(static_cast<std::uint32_t>(playingRow), query)) {
                Decide(PoseSearchReason::InvalidSettings, "the playing row could not be read", playingRow);
                return std::nullopt;
            }
        }
        std::string notes;
        FillBound(*entry, context, query, notes);
        Native::SearchFilter filter = m_filter;
        // The numbers conditions read: what the rays found, then the graph's own.
        std::function<bool(const std::string&, double&)> numbers = context.numberParameter;
        const bool traversalWanted = TraversalWanted(context);
        if (!m_settings.probePosition.empty() && (!m_categoryMasks.empty() || entry->hasRequirements || traversalWanted)) {
            MeasureEnvironment(context, notes);
            numbers = [this, &context](const std::string& name, double& out) {
                if (EnvironmentValue(m_environment, name, out)) {
                    return m_environmentKnown;
                }
                return context.numberParameter && context.numberParameter(name, out);
            };
        }
        if (!m_categoryMasks.empty()) {
            MovementState state;
            PlanarVector wanted;
            if (m_settings.movementVelocity.empty() ? WantedVelocity(context, wanted, notes)
                                                    : ReadPlanar(context, m_settings.movementVelocity, wanted, notes)) {
                const MovementInput input = MovementInputOf(wanted.x, wanted.z);
                state.hasVelocity = true;
                state.speed = input.speed;
                state.directionDegrees = input.directionDegrees;
            }
            state.number = numbers;
            m_category = m_movement.Select(state, m_category,
                                                     MovementMargins{m_settings.movementSpeedMargin, m_settings.movementDirectionMargin,
                                                                     m_settings.movementParameterMargin});
            if (m_category < 0) {
                notes += (notes.empty() ? "" : "; ") + std::string{"no movement category fits"};
            }
            if (m_category >= 0) {
                filter.requireAny = m_categoryMasks[static_cast<std::size_t>(m_category)];
            }
        }

        // A traversal: the surroundings fit a rule, so only the clips that serve it can be chosen.
        TraversalPlan traversal;
        if (traversalWanted) {
            traversal = PlanTraversalHere(context, *entry, numbers, notes);
            if (traversal.active) {
                // Its poses carry the traversal's tags, not the movement category's.
                filter.requireAny = 0U;
            }
        }

        if (m_settings.traversalOnly && !traversal.active) {
            // A traversal node has nothing to do until a rule fits and the graph (if it asks) wants one.
            Decide(PoseSearchReason::NoCandidate,
                   notes.empty() ? std::string{"no traversal to play"} : "no traversal to play; " + notes, playingRow);
            return std::nullopt;
        }

        float currentCost = -1.0F;
        if (playingRow >= 0) {
            std::vector<float> row(database.Dimensions());
            if (database.ReadRow(static_cast<std::uint32_t>(playingRow), row)) {
                float sum = 0.0F;
                for (std::size_t i = 0U; i < row.size(); ++i) {
                    const float d = query[i] - row[i];
                    sum += d * d;
                }
                currentCost = sum;
            }
        }

        // A pose the filter now refuses (the category changed) is left at once, whatever it would cost to switch.
        // A clip can only be played where its requirements hold.
        const auto feasible = [&](const std::uint32_t clip) {
            if (clip >= entry->clipRequirements.size()) {
                return true;
            }
            for (const MovementCondition& condition : entry->clipRequirements[clip]) {
                double value = 0.0;
                if (!numbers || !numbers(condition.parameter, value) || !std::isfinite(value) || value < condition.min ||
                    value > condition.max) {
                    return false;
                }
            }
            return true;
        };
        bool playingAllowed = playingClip < 0 || feasible(static_cast<std::uint32_t>(playingClip));
        if (playingClip >= 0 && traversal.active) {
            // While a traversal is on, only a clip that serves it may carry on playing.
            playingAllowed = playingAllowed && static_cast<std::size_t>(playingClip) < traversal.allowed.size() &&
                             traversal.allowed[static_cast<std::size_t>(playingClip)] != 0U;
        }
        if (playingRow >= 0 && playingAllowed) {
            const std::uint32_t tags = database.Sample(static_cast<std::uint32_t>(playingRow)).tags;
            playingAllowed = (tags & filter.requireAll) == filter.requireAll &&
                             (filter.requireAny == 0U || (tags & filter.requireAny) != 0U) && (tags & filter.forbid) == 0U;
        }

        std::array<SearchHit, Native::kMaximumNeighbours> hits{};
        SearchQuery request;
        request.features = query;
        request.k = m_settings.candidates;
        request.filter = filter;
        // Clips whose requirements do not hold here never reach the search, so they cannot crowd out the ones that do.
        std::uint32_t infeasible = 0U;
        if (entry->hasRequirements || entry->hasMirrored || traversal.active) {
            m_allowedClips.assign(database.Clips().size(), 1U);
            for (std::uint32_t clip = 0U; clip < m_allowedClips.size(); ++clip) {
                if (database.Clips()[clip].mirrored) {
                    m_allowedClips[clip] = 0U;   // not playable by the host yet
                } else if (traversal.active && (clip >= traversal.allowed.size() || traversal.allowed[clip] == 0U)) {
                    m_allowedClips[clip] = 0U;   // does not serve the traversal that fits
                } else if (!feasible(clip)) {
                    m_allowedClips[clip] = 0U;
                    ++infeasible;
                }
            }
            request.filter.allowedClips = m_allowedClips;
        }
        request.normalized = true;
        const SearchOutcome outcome = m_cache.Search(database, request, hits, m_frame);
        if (!outcome.IsOk()) {
            Decide(PoseSearchReason::InvalidSettings, outcome.message, playingRow, true);
            return std::nullopt;
        }

        // The best candidate that is not just the pose already playing.
        const SearchHit* best = nullptr;
        std::uint32_t considered = 0U;
        bool skippedNeighbor = false;
        for (std::uint32_t i = 0U; i < outcome.found; ++i) {
            const SearchHit& hit = hits[i];
            const DatabaseSample sample = database.Sample(hit.row);
            ++considered;
            const bool nearPlaying = playingClip >= 0 && static_cast<std::int32_t>(sample.clip) == playingClip &&
                                     std::fabs(static_cast<double>(sample.time) - playingRowTime) <=
                                         static_cast<double>(m_settings.neighborhood);
            if (nearPlaying) {
                skippedNeighbor = true;
                continue;
            }
            best = &hit;
            break;
        }

        PoseSearchDecision decision;
        decision.currentCost = currentCost;
        decision.candidatesConsidered = considered;
        decision.rowsEvaluated = outcome.stats.rowsEvaluated;
        decision.fromCache = outcome.fromCache;
        if (infeasible > 0U) {
            notes += (notes.empty() ? "" : "; ") + std::to_string(infeasible) + " clip(s) refused by their requirements";
        }
        decision.message = notes;
        decision.route = m_route;
        if (outcome.found == 0U) {
            decision.reason = PoseSearchReason::NoCandidate;
            PublishDecision(std::move(decision), playingRow, -1, true, query);
            return std::nullopt;
        }
        if (best == nullptr) {
            decision.reason = skippedNeighbor ? PoseSearchReason::AlreadyBest : PoseSearchReason::NoCandidate;
            decision.row = playingRow;
            PublishDecision(std::move(decision), playingRow, -1, true, query);
            return std::nullopt;
        }
        decision.candidateCost = best->distance;

        bool take = false;
        if (!context.playing) {
            decision.reason = PoseSearchReason::Initial;
            take = true;
        } else if (playingRow < 0) {
            decision.reason = m_routeChanged ? PoseSearchReason::RouteChanged : PoseSearchReason::Initial;
            take = true;
        } else if (clipEnded) {
            decision.reason = PoseSearchReason::ClipEnded;
            take = true;
        } else if (!playingAllowed) {
            decision.reason = PoseSearchReason::FilterExcludesPlaying;
            take = true;
        } else if (m_sinceSwitch >= m_settings.minimumSwitch &&
                   best->distance < currentCost * (1.0F - m_settings.minimumImprovement)) {
            decision.reason = PoseSearchReason::BetterMatch;
            take = true;
        } else {
            decision.reason = PoseSearchReason::KeepCurrent;
            decision.row = playingRow;
        }
        if (!take) {
            PublishDecision(std::move(decision), playingRow, best->row, true, query);
            return std::nullopt;
        }

        const DatabaseSample sample = database.Sample(best->row);
        decision.row = best->row;
        decision.clipId = database.Clips()[sample.clip].id;
        decision.timeSeconds = sample.time;
        decision.switched = true;
        PublishDecision(std::move(decision), playingRow, best->row, true, query);
        m_sinceSwitch = 0.0F;
        m_routeChanged = false;

        Playback playback;
        playback.clip = entry->clipGuids[sample.clip];
        const float clipSpeed = database.Clips()[sample.clip].speed;
        m_chosenClip = static_cast<std::int32_t>(sample.clip);
        playback.timeSeconds = static_cast<double>(sample.time) * static_cast<double>(clipSpeed);
        playback.speed = m_settings.playbackSpeed * clipSpeed;
        playback.loop = database.Clips()[sample.clip].looping;
        playback.fadeSeconds = context.playing ? m_settings.blend : 0.0F;
        return playback;
    }

private:
    struct TraceBuffer final {
        std::deque<PoseSearchTraceFrame> frames;
        std::uint64_t dropped = 0U;
        std::string requestedDatabase;
        ClipGuid playingClip = 0U;
        double playingTimeSeconds = 0.0;
        std::vector<float> rowScratch;
    };

    [[nodiscard]] static SearchSettings MakeCacheSettings(const Settings& settings, const SearchSettings& defaults) {
        SearchSettings cache = defaults;
        cache.cacheCapacity = settings.cache ? settings.cacheCapacity : 0U;
        cache.cacheMaxAgeFrames = settings.cacheMaxAgeFrames;
        return cache;
    }

    [[nodiscard]] PoseSearchTraceRow TraceRow(const std::int64_t row) const {
        if (row < 0 || !m_entry || row >= m_entry->database->SampleCount()) {
            return {};
        }
        const DatabaseSample sample = m_entry->database->Sample(static_cast<std::uint32_t>(row));
        return {row, m_entry->clipGuids[sample.clip], m_entry->database->Clips()[sample.clip].id, sample.time};
    }

    [[nodiscard]] std::vector<PoseSearchTracePathPoint> TracePath(const std::span<const float> row) const {
        const PoseDatabase& database = *m_entry->database;
        const auto& channels = database.Schema().channels;
        // Show one matching position/facing pair. Multiple channels may represent different
        // spaces or roles; never connect different position channels as one line.
        const auto channelOf = [&](const ChannelKind kind) {
            return std::find_if(channels.begin(), channels.end(), [&](const FeatureChannel& channel) {
                return channel.kind == kind && channel.weight > 0.0F;
            });
        };
        const auto position = channelOf(ChannelKind::TrajectoryPosition);
        const auto facing = channelOf(ChannelKind::TrajectoryFacing);
        if (position == channels.end() || row.size() != database.Dimensions()) return {};

        const auto decode = [&](const std::uint32_t dim) -> std::optional<float> {
            const auto scale = database.Dimension(dim);
            if (!std::isfinite(scale.weight) || scale.weight == 0.0F || !std::isfinite(scale.std) || scale.std <= 0.0F) {
                return std::nullopt;
            }
            const float raw = row[dim] / scale.weight * scale.std + scale.mean;
            return std::isfinite(raw) ? std::optional<float>{raw} : std::nullopt;
        };
        const auto values = [&](const ChannelSpan& span) -> std::optional<std::array<float, 2>> {
            if (span.dimensions != 2U || span.firstDimension >= row.size() ||
                row.size() - span.firstDimension < 2U) return std::nullopt;
            const auto x = decode(span.firstDimension);
            const auto z = decode(span.firstDimension + 1U);
            return x && z ? std::optional{std::array{*x, *z}} : std::nullopt;
        };
        std::vector<PoseSearchTracePathPoint> path;
        constexpr std::size_t kPathPointLimit = 48U;
        for (const auto& span : m_entry->spans) {
            if (span.kind != ChannelKind::TrajectoryPosition || span.channelId != position->id ||
                span.offsetIndex >= position->offsetsSeconds.size()) continue;
            const auto at = values(span);
            const float seconds = position->offsetsSeconds[span.offsetIndex];
            if (!at || !std::isfinite(seconds)) continue;
            if (path.size() == kPathPointLimit) break;
            path.push_back({seconds, *at, std::nullopt});
        }
        for (const auto& span : m_entry->spans) {
            if (facing == channels.end() || span.kind != ChannelKind::TrajectoryFacing || span.channelId != facing->id ||
                span.offsetIndex >= facing->offsetsSeconds.size()) continue;
            const float at = facing->offsetsSeconds[span.offsetIndex];
            const auto point = std::find_if(path.begin(), path.end(), [at](const auto& p) {
                return std::fabs(p.seconds - at) <= 1.0e-5F;
            });
            if (point != path.end()) point->facing = values(span);
        }
        std::ranges::sort(path, {}, &PoseSearchTracePathPoint::seconds);
        return path;
    }

    void TraceChannelCosts(PoseSearchTraceFrame& frame, const std::span<const float> query) {
        if (query.empty() || !m_entry) {
            return;
        }
        const PoseDatabase& database = *m_entry->database;
        if (query.size() != database.Dimensions()) {
            return;
        }
        frame.queryPath = TracePath(query);
        auto& row = m_trace->rowScratch;
        const auto contribute = [&](const PoseSearchTraceRow& ref, const bool playing) {
            if (ref.row < 0) {
                return;
            }
            row.resize(query.size());
            if (!database.ReadRow(static_cast<std::uint32_t>(ref.row), row)) {
                return;
            }
            if (playing) frame.continuingPath = TracePath(row);
            if (!playing && frame.selected.row == frame.candidate.row) frame.selectedPath = TracePath(row);
            if (frame.channelCosts.empty()) {
                const auto& channels = database.Schema().channels;
                frame.channelCosts.reserve(channels.size());
                for (const FeatureChannel& channel : channels) {
                    frame.channelCosts.push_back({channel.id});
                }
            }
            for (auto& cost : frame.channelCosts) {
                (playing ? cost.continuing : cost.candidate) = 0.0F;
            }
            std::size_t first = 0U;
            for (const FeatureBlock& block : database.Compiled().blocks) {
                const std::uint32_t width = ChannelKindDimensions(block.kind);
                if (block.channelIndex >= 0) {
                    auto& channel = frame.channelCosts[static_cast<std::size_t>(block.channelIndex)];
                    float& cost = playing ? channel.continuing : channel.candidate;
                    for (std::size_t i = first; i < first + width; ++i) {
                        const float delta = query[i] - row[i];
                        cost += delta * delta;
                    }
                }
                first += width;  // alignment padding belongs to no channel and contributes no distance
            }
        };
        // Use the actual normalized query and its exact rows, not another search or a re-normalized input.
        contribute(frame.continuing, true);
        contribute(frame.candidate, false);
        if (frame.selected.row >= 0 && frame.selected.row == frame.continuing.row) {
            frame.selectedPath = frame.continuingPath;
        }
    }

    void PublishDecision(PoseSearchDecision decision, const std::int64_t continuing, const std::int64_t candidate,
                         const bool searched, const std::span<const float> query = {}) {
        m_decision = std::move(decision);
        if (!m_trace) {
            return;
        }
        PoseSearchTraceFrame frame;
        frame.inputFrame = m_frame;
        frame.reason = m_decision.reason;
        frame.message = m_decision.message;
        frame.matchedRoute = m_route;
        frame.requestedDatabase = m_trace->requestedDatabase;
        frame.activeRoute = m_activeRoute;
        frame.activeDatabase = m_databaseName;
        frame.playingClip = m_trace->playingClip;
        frame.playingTimeSeconds = m_trace->playingTimeSeconds;
        frame.continuing = TraceRow(continuing);
        frame.candidate = TraceRow(candidate);
        frame.selected = TraceRow(m_decision.row);
        frame.continuingCost = m_decision.currentCost;
        frame.candidateCost = m_decision.candidateCost;
        frame.candidatesConsidered = m_decision.candidatesConsidered;
        frame.rowsEvaluated = m_decision.rowsEvaluated;
        frame.searched = searched;
        frame.fromCache = m_decision.fromCache;
        frame.switched = m_decision.switched;
        TraceChannelCosts(frame, query);
        if (m_trace->frames.size() == kPoseSearchTraceCapacity) {
            m_trace->frames.pop_front();
            ++m_trace->dropped;
        }
        m_trace->frames.push_back(std::move(frame));
    }

    void Decide(const PoseSearchReason reason, std::string message, const std::int64_t continuing = -1,
                const bool searched = false) {
        PoseSearchDecision decision;
        decision.reason = reason;
        decision.message = std::move(message);
        decision.route = m_route;
        PublishDecision(std::move(decision), continuing, -1, searched);
    }

    /// Resolves the tag filter and checks the bindings against a database.
    [[nodiscard]] std::string Prepare(const LibraryEntry& entry) {
        if (std::string problem = CheckAgainst(m_settings, entry); !problem.empty()) {
            return problem;
        }
        const PoseSchema& schema = entry.database->Schema();
        std::uint32_t mask = 0U;
        m_filter = Native::SearchFilter{};
        (void)TagMask(m_settings.requireTags, schema, mask);
        m_filter.requireAll = mask;
        (void)TagMask(m_settings.requireAnyTags, schema, mask);
        m_filter.requireAny = mask;
        (void)TagMask(m_settings.forbidTags, schema, mask);
        m_filter.forbid = mask;
        m_categoryMasks.clear();
        m_movement = EffectiveMovement(m_settings, entry);
        for (const MovementCategory& category : m_movement.Categories()) {
            std::uint32_t categoryMask = 0U;
            for (const std::string& tag : category.tags) {
                categoryMask |= 1U << static_cast<std::uint32_t>(std::find(schema.tags.begin(), schema.tags.end(), tag) -
                                                                  schema.tags.begin());
            }
            m_categoryMasks.push_back(categoryMask);
        }
        m_category = -1;
        return {};
    }

    /// Overwrites the query's dimensions for every bound block whose parameter the graph has.
    void FillBound(const LibraryEntry& entry, const StepInput& context, std::vector<float>& query,
                   std::string& notes) const {
        const PoseDatabase& database = *entry.database;
        FillPredicted(entry, context, query, notes);
        FillFromHistory(entry, query, notes);
        for (const auto& [channel, binding] : m_settings.bindings) {
            for (const ChannelSpan& span : entry.spans) {
                if (span.channelId != channel) {
                    continue;
                }
                const std::string name = span.offsetCount > 1U ? binding + "." + std::to_string(span.offsetIndex) : binding;
                if (span.dimensions == 1U) {
                    // A one-value channel (facing angle, clip time, joint distance) is bound to a number parameter.
                    double number = 0.0;
                    if (!context.numberParameter || !context.numberParameter(name, number)) {
                        notes += (notes.empty() ? "" : "; ") + std::string{"no number parameter \""} + name + "\"";
                        continue;
                    }
                    const DatabaseDimension dimension = database.Dimension(span.firstDimension);
                    query[span.firstDimension] = ((static_cast<float>(number) - dimension.mean) / dimension.std) * dimension.weight;
                    continue;
                }
                Math::Vector3 vector;
                if (!context.vectorParameter || !context.vectorParameter(name, vector)) {
                    notes += (notes.empty() ? "" : "; ") + std::string{"no Vector3 parameter \""} + name + "\"";
                    continue;
                }
                const bool planar = span.dimensions == 2U;   // two values read the x and z of the Vector3
                const std::array<float, 3> raw = planar ? std::array<float, 3>{vector.x, vector.z, 0.0F}
                                                        : std::array<float, 3>{vector.x, vector.y, vector.z};
                for (std::uint32_t d = 0U; d < span.dimensions; ++d) {
                    const std::uint32_t at = span.firstDimension + d;
                    const DatabaseDimension dimension = database.Dimension(at);
                    query[at] = ((raw[d] - dimension.mean) / dimension.std) * dimension.weight;
                }
            }
        }
    }

    /// Whether a traversal may be on this step: the node has rules and the graph is not saying it does not want one.
    [[nodiscard]] bool TraversalWanted(const StepInput& context) const {
        if (m_settings.traversalRules.empty() || m_traversals == nullptr) {
            return false;
        }
        if (m_settings.traversalRequest.empty()) {
            return true;
        }
        double asked = 0.0;
        return context.numberParameter && context.numberParameter(m_settings.traversalRequest, asked) && asked > 0.5;
    }

    /// Measures the shape ahead and works out which rule it fits and which clips serve it.
    TraversalPlan PlanTraversalHere(const StepInput& context, const LibraryEntry& entry,
                                    const std::function<bool(const std::string&, double&)>& graphNumbers, std::string& notes) {
        TraversalPlan none;
        const auto say = [&](const std::string& text) { notes += (notes.empty() ? "" : "; ") + text; };
        const std::shared_ptr<const TraversalRules> rules = m_traversals->Find(m_settings.traversalRules);
        if (rules == nullptr) {
            say("the traversal rules \"" + m_settings.traversalRules + "\" are not loaded");
            return none;
        }
        Math::Vector3 position;
        if (!context.raycast || !context.vectorParameter || !context.vectorParameter(m_settings.probePosition, position)) {
            say("no rays or no position to measure a traversal from");
            return none;
        }
        double heading = 0.0;
        if (!m_settings.probeHeading.empty() &&
            !(context.numberParameter && context.numberParameter(m_settings.probeHeading, heading))) {
            say("no number parameter \"" + m_settings.probeHeading + "\"");
            return none;
        }
        if (rules != m_traversalRules || m_coverageEntry.get() != &entry) {
            m_coverage = CoverTraversal(*rules, entry);
            m_traversalRules = rules;
            m_coverageEntry = m_entry;
        }
        const std::uint32_t mask = m_settings.probeLayerMask;
        const SurroundingShape shape = MeasureShape(
            position, static_cast<float>(heading), m_settings.shape,
            [&](const Math::Vector3& origin, const Math::Vector3& direction, const float range, ProbeHit& hit) {
                return context.raycast(origin, direction, range, mask, hit);
            });
        // The numbers a rule or a clip's requirement reads: the shape ahead, then the environment and the graph's own.
        const TraversalNumberFn all = ShapeNumbers(shape, graphNumbers);
        const auto feasibleClip = [&](const std::uint32_t clip) {
            if (clip >= entry.clipRequirements.size()) {
                return true;
            }
            for (const MovementCondition& condition : entry.clipRequirements[clip]) {
                double value = 0.0;
                if (!all(condition.parameter, value) || !std::isfinite(value) || value < condition.min || value > condition.max) {
                    return false;
                }
            }
            return true;
        };
        TraversalPlan plan = PlanTraversal(*rules, m_coverage, all, feasibleClip, entry.database->Clips().size());
        if (!plan.active && plan.unplayable.empty() && plan.usable.empty()) {
            return plan;   // nothing fits: ordinary search, no note
        }
        say(plan.note);
        return plan;
    }

    /// Casts the probe rays from where the character is.
    void MeasureEnvironment(const StepInput& context, std::string& notes) {
        m_environmentKnown = false;
        Math::Vector3 position;
        if (!context.raycast) {
            notes += (notes.empty() ? "" : "; ") + std::string{"this host has no physics to probe with"};
            return;
        }
        if (!context.vectorParameter || !context.vectorParameter(m_settings.probePosition, position)) {
            notes += (notes.empty() ? "" : "; ") + std::string{"no Vector3 parameter \""} + m_settings.probePosition + "\"";
            return;
        }
        double heading = 0.0;
        if (!m_settings.probeHeading.empty() &&
            !(context.numberParameter && context.numberParameter(m_settings.probeHeading, heading))) {
            notes += (notes.empty() ? "" : "; ") + std::string{"no number parameter \""} + m_settings.probeHeading + "\"";
            return;
        }
        const std::uint32_t mask = m_settings.probeLayerMask;
        m_environment = ProbeEnvironment(position, static_cast<float>(heading), m_settings.probe,
                                         [&](const Math::Vector3& origin, const Math::Vector3& direction, const float range, ProbeHit& hit) {
                                             return context.raycast(origin, direction, range, mask, hit);
                                         });
        m_environmentKnown = true;
    }

    static bool ReadPlanar(const StepInput& context, const std::string& name, PlanarVector& out, std::string& notes) {
        Math::Vector3 vector;
        if (name.empty() || !context.vectorParameter || !context.vectorParameter(name, vector)) {
            notes += (notes.empty() ? "" : "; ") + std::string{"no Vector3 parameter \""} + name + "\"";
            return false;
        }
        out = PlanarVector{vector.x, vector.z};
        return true;
    }

    /// What the character is asked to do, as a velocity in its frame: the velocity parameter, or the one that takes
    /// it from where it is to the path's target.
    bool WantedVelocity(const StepInput& context, PlanarVector& out, std::string& notes) const {
        if (m_settings.pathTarget.empty()) {
            return ReadPlanar(context, m_settings.predictVelocity, out, notes);
        }
        PathInput path;
        path.speed = m_settings.pathSpeed;
        path.arrivalRadius = m_settings.pathArrival;
        path.stopRadius = m_settings.pathStop;
        if (!ReadPlanar(context, m_settings.pathPosition, path.position, notes) ||
            !ReadPlanar(context, m_settings.pathTarget, path.target, notes)) {
            return false;
        }
        if (!m_settings.pathHeading.empty()) {
            double heading = 0.0;
            if (!context.numberParameter || !context.numberParameter(m_settings.pathHeading, heading)) {
                notes += (notes.empty() ? "" : "; ") + std::string{"no number parameter \""} + m_settings.pathHeading + "\"";
                return false;
            }
            path.headingRadians = static_cast<float>(heading);
        }
        out = PathVelocity(path);
        return true;
    }

    /// Adds this frame to the recorded path (when the node has `history.position`).
    void RecordHistory(const StepInput& context) {
        if (m_settings.historyPosition.empty()) {
            return;
        }
        if (!m_history || m_history->WindowSeconds() != m_settings.historySeconds) {
            m_history.emplace(m_settings.historySeconds);
        }
        m_historyClock += context.deltaSeconds;
        Math::Vector3 position;
        if (!context.vectorParameter || !context.vectorParameter(m_settings.historyPosition, position)) {
            m_history->Clear();
            m_historyMissing = "no Vector3 parameter \"" + m_settings.historyPosition + "\"";
            return;
        }
        double heading = 0.0;
        if (!m_settings.historyHeading.empty() && !(context.numberParameter && context.numberParameter(m_settings.historyHeading, heading))) {
            m_history->Clear();
            m_historyMissing = "no number parameter \"" + m_settings.historyHeading + "\"";
            return;
        }
        m_historyMissing.clear();
        m_history->Record(m_historyClock, PlanarVector{position.x, position.z}, static_cast<float>(heading));
    }

    /// The past offsets (before now) of the trajectory and root-velocity channels nobody bound, from where the character
    /// really was. An offset the recorded path does not reach back to keeps what the prediction (if any) gave it.
    void FillFromHistory(const LibraryEntry& entry, std::vector<float>& query, std::string& notes) const {
        if (m_settings.historyPosition.empty()) {
            return;
        }
        if (!m_historyMissing.empty()) {
            notes += (notes.empty() ? "" : "; ") + m_historyMissing;
            return;
        }
        if (!m_history) {
            return;
        }
        const PoseDatabase& database = *entry.database;
        const auto& channels = database.Schema().channels;
        bool notReached = false;
        for (const ChannelSpan& span : entry.spans) {
            if (span.kind != ChannelKind::TrajectoryPosition && span.kind != ChannelKind::TrajectoryFacing && span.kind != ChannelKind::RootVelocity) {
                continue;
            }
            const bool bound = std::any_of(m_settings.bindings.begin(), m_settings.bindings.end(),
                                           [&](const auto& binding) { return binding.first == span.channelId; });
            const auto channel = std::find_if(channels.begin(), channels.end(), [&](const FeatureChannel& c) { return c.id == span.channelId; });
            if (bound || channel == channels.end() || span.offsetIndex >= channel->offsetsSeconds.size()) {
                continue;
            }
            const float offset = channel->offsetsSeconds[span.offsetIndex];
            if (offset >= 0.0F) {
                continue;
            }
            HistoryPoint point;
            if (!m_history->Sample(-offset, point)) {
                notReached = true;
                continue;
            }
            std::array<float, 3> raw{};
            if (span.kind == ChannelKind::TrajectoryPosition) {
                raw = {point.position.x, point.position.z, 0.0F};
            } else if (span.kind == ChannelKind::TrajectoryFacing) {
                raw = {point.facing.x, point.facing.z, 0.0F};
            } else {
                raw = {point.velocity.x, 0.0F, point.velocity.z};
            }
            for (std::uint32_t d = 0U; d < span.dimensions && d < raw.size(); ++d) {
                const std::uint32_t at = span.firstDimension + d;
                const DatabaseDimension dimension = database.Dimension(at);
                query[at] = ((raw[d] - dimension.mean) / dimension.std) * dimension.weight;
            }
        }
        if (notReached) {
            notes += (notes.empty() ? "" : "; ") + std::string{"the recorded path does not reach back far enough yet"};
        }
    }

    /// The trajectory channels nobody bound, from what the player asks for.
    void FillPredicted(const LibraryEntry& entry, const StepInput& context, std::vector<float>& query, std::string& notes) const {
        if (m_settings.predictVelocity.empty() && m_settings.pathTarget.empty()) {
            return;
        }
        const auto read = [&](const std::string& name, PlanarVector& out) {
            Math::Vector3 vector;
            if (name.empty() || !context.vectorParameter || !context.vectorParameter(name, vector)) {
                return false;
            }
            out = PlanarVector{vector.x, vector.z};
            return true;
        };
        TrajectoryInput input;
        input.halflifeSeconds = m_settings.predictHalflife;
        if (!WantedVelocity(context, input.desiredVelocity, notes)) {
            return;
        }
        // Without a current velocity the character is taken to be moving as asked already.
        if (!read(m_settings.predictCurrent, input.currentVelocity)) {
            input.currentVelocity = input.desiredVelocity;
        }
        static_cast<void>(read(m_settings.predictFacing, input.desiredFacing));
        const PoseDatabase& database = *entry.database;
        for (const ChannelSpan& span : entry.spans) {
            if (span.kind != ChannelKind::TrajectoryPosition && span.kind != ChannelKind::TrajectoryFacing) {
                continue;
            }
            const bool bound = std::any_of(m_settings.bindings.begin(), m_settings.bindings.end(),
                                           [&](const auto& binding) { return binding.first == span.channelId; });
            if (bound) {
                continue;
            }
            const auto& channels = database.Schema().channels;
            const auto channel = std::find_if(channels.begin(), channels.end(), [&](const FeatureChannel& c) { return c.id == span.channelId; });
            if (channel == channels.end() || span.offsetIndex >= channel->offsetsSeconds.size()) {
                continue;
            }
            const TrajectoryPoint point = PredictTrajectory(input, channel->offsetsSeconds[span.offsetIndex]);
            const PlanarVector value = span.kind == ChannelKind::TrajectoryPosition ? point.position : point.facing;
            const std::array<float, 2> raw{value.x, value.z};
            for (std::uint32_t d = 0U; d < span.dimensions && d < raw.size(); ++d) {
                const std::uint32_t at = span.firstDimension + d;
                const DatabaseDimension dimension = database.Dimension(at);
                query[at] = ((raw[d] - dimension.mean) / dimension.std) * dimension.weight;
            }
        }
    }

    std::shared_ptr<PoseDatabaseLibrary> m_library;
    std::shared_ptr<RouterLibrary> m_routers;
    std::shared_ptr<TraversalLibrary> m_traversals;
    Settings m_settings;
    /// Which clips serve which rule, for the rule set and database it was worked out for.
    std::shared_ptr<const TraversalRules> m_traversalRules;
    std::shared_ptr<const LibraryEntry> m_coverageEntry;
    TraversalCoverage m_coverage;
    /// The database the node follows now, the one a changed route points to and for how long it has, and whether the
    /// last change of database came from the router.
    std::string m_databaseName;
    std::string m_route;
    std::string m_activeRoute;
    std::string m_pendingDatabase;
    float m_pendingSeconds = 0.0F;
    bool m_routeChanged = false;
    SearchCache m_cache;
    std::vector<std::uint8_t> m_allowedClips;
    std::shared_ptr<const LibraryEntry> m_entry;
    /// The database clip (a copy, possibly time-warped) this node last asked the host to play; -1 before any.
    std::int32_t m_chosenClip = -1;
    Native::SearchFilter m_filter;
    std::vector<std::uint32_t> m_categoryMasks;
    /// The categories in force for the database being searched.
    MovementSelector m_movement;
    int m_category = -1;
    EnvironmentSample m_environment;
    bool m_environmentKnown = false;
    bool m_prepared = false;
    std::uint64_t m_frame = 0U;
    std::uint64_t m_searches = 0U;
    std::optional<PoseHistory> m_history;
    float m_historyClock = 0.0F;
    std::string m_historyMissing;
    float m_sinceSearch = 0.0F;
    float m_sinceSwitch = 1.0e6F;
    PoseSearchDecision m_decision;
    std::shared_ptr<TraceBuffer> m_trace;
};

} // namespace

std::string_view PoseSearchReasonName(const PoseSearchReason reason) noexcept {
    switch (reason) {
    case PoseSearchReason::None:
        return "none";
    case PoseSearchReason::Initial:
        return "initial pose";
    case PoseSearchReason::ClipEnded:
        return "clip ended";
    case PoseSearchReason::BetterMatch:
        return "better match";
    case PoseSearchReason::FilterExcludesPlaying:
        return "the playing pose no longer passes the filter";
    case PoseSearchReason::KeepCurrent:
        return "keeping the playing pose";
    case PoseSearchReason::AlreadyBest:
        return "the playing pose is the best match";
    case PoseSearchReason::NoCandidate:
        return "no candidate passed the filter";
    case PoseSearchReason::NoDatabase:
        return "no database";
    case PoseSearchReason::NoRoute:
        return "no route";
    case PoseSearchReason::RouteChanged:
        return "the router chose another database";
    case PoseSearchReason::InvalidSettings:
        return "invalid settings";
    }
    return "?";
}

std::vector<NodeSetting> NodeSettingsOfProfile(const EnvironmentProfile& profile) {
    std::vector<NodeSetting> out;
    const auto number = [&out](const char* name, const float value) {
        NodeSetting setting;
        setting.name = name;
        setting.kind = SettingKind::Float;
        setting.value = value;
        out.push_back(std::move(setting));
    };
    const ProbeSettings& p = profile.probe;
    number("probe.stepUp", p.stepUp);
    number("probe.groundRange", p.groundRange);
    number("probe.waistHeight", p.waistHeight);
    number("probe.wallRange", p.wallRange);
    number("probe.maxObstacleHeight", p.maxObstacleHeight);
    number("probe.ceilingRange", p.ceilingRange);
    number("probe.ledgeDistance", p.ledgeDistance);
    number("probe.ledgeRange", p.ledgeRange);
    number("probe.sideRange", p.sideRange);
    const ShapeSettings& h = profile.shape;
    number("shape.faceRange", h.faceRange);
    number("shape.maxHeight", h.maxHeight);
    number("shape.maxDepth", h.maxDepth);
    number("shape.maxWidth", h.maxWidth);
    number("shape.step", h.step);
    number("shape.topTolerance", h.topTolerance);
    number("shape.landingRange", h.landingRange);
    number("shape.levelTolerance", h.levelTolerance);
    number("shape.clearanceRange", h.clearanceRange);
    number("shape.gapRange", h.gapRange);
    number("shape.gapDepthRange", h.gapDepthRange);
    number("shape.gapMinimumDrop", h.gapMinimumDrop);
    number("shape.stepUp", h.stepUp);
    NodeSetting heights;
    heights.name = "shape.faceHeights";
    heights.kind = SettingKind::Text;
    for (std::size_t i = 0U; i < h.faceHeights.size(); ++i) {
        char buffer[32];
        std::snprintf(buffer, sizeof(buffer), "%.9g", static_cast<double>(h.faceHeights[i]));
        heights.text += (i == 0U ? "" : ",") + std::string(buffer);
    }
    out.push_back(std::move(heights));
    return out;
}

std::string ValidatePoseSearchSettings(const std::vector<NodeSetting>& nodeSettings, const PoseDatabaseLibrary& library,
                                       const SearchSettings& defaults, const RouterLibrary* routers,
                                       const TraversalLibrary* traversals) {
    Settings settings;
    if (std::string problem = ReadSettings(nodeSettings, defaults, settings); !problem.empty()) {
        return problem;
    }
    if (!settings.router.empty() && routers == nullptr) {
        return "the node follows a router, but there is no router library";
    }
    if (!settings.traversalRules.empty() && traversals == nullptr) {
        return "the node uses traversal rules, but there is no traversal library";
    }
    // Names that cannot be checked until the database is loaded are not an error before that.
    std::vector<std::string> databases;
    if (settings.router.empty()) {
        databases.push_back(settings.database);
    } else {
        // Every database the router (and the routers it names) can give.
        std::vector<std::string> pending{settings.router};
        std::unordered_set<std::string> seen;
        while (!pending.empty()) {
            const std::string id = std::move(pending.back());
            pending.pop_back();
            if (!seen.insert(id).second) {
                continue;
            }
            const std::shared_ptr<const Router> router = routers->Find(id);
            if (router == nullptr) {
                continue;
            }
            for (const RouterRoute& route : router->routes) {
                if (!route.database.empty()) {
                    databases.push_back(route.database);
                } else {
                    pending.push_back(route.router);
                }
            }
        }
    }
    for (const std::string& name : databases) {
        if (const std::shared_ptr<const LibraryEntry> entry = library.Find(name); entry != nullptr) {
            if (std::string problem = CheckAgainst(settings, *entry); !problem.empty()) {
                return settings.router.empty() ? problem : "database \"" + name + "\": " + problem;
            }
        }
    }
    return {};
}

std::unique_ptr<PoseSearchNode> CreatePoseSearchNode(const std::vector<NodeSetting>& nodeSettings,
                                                     std::shared_ptr<PoseDatabaseLibrary> library, const SearchSettings& defaults,
                                                     std::shared_ptr<RouterLibrary> routers,
                                                     std::shared_ptr<TraversalLibrary> traversals) {
    Settings settings;
    if (library == nullptr || !ReadSettings(nodeSettings, defaults, settings).empty()) {
        return nullptr;
    }
    if (!settings.traversalRules.empty() && traversals == nullptr) {
        return nullptr;
    }
    if (!settings.router.empty() && routers == nullptr) {
        return nullptr;
    }
    return std::make_unique<Instance>(std::move(library), std::move(routers), std::move(traversals), defaults, std::move(settings));
}

} // namespace AE::PoseDrive
