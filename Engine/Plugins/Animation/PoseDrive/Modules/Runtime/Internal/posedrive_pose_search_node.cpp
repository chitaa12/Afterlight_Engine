// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "posedrive_pose_search_node.h"

#include "posedrive_router.h"
#include "posedrive_stop_distance.h"
#include "posedrive_start_distance.h"
#include "posedrive_movement_pivot.h"
#include "posedrive_movement_turn.h"
#include "posedrive_explicit_turn.h"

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
    std::optional<StopDistanceEntry> stopEntry;
    std::optional<StartDistanceSettings> startDistance;
    std::optional<MovementPivot> movementPivot;
    bool automatic = false;
    bool databaseMotion = false;
    std::vector<MovementTurnProfile> turnProfiles;
    std::string turnPreset;
    double turnRearm = 25, turnSeam = 8, turnRate = 4;
    float turnSettle = 0.F;  // inherit Blend unless authored
    bool rearRight = false;
    float autoMinSpeed = .8F, autoStopTolerance = .005F;
    std::optional<ExplicitTurn::MovementTurnInputs> explicitTurnInputs;
    std::vector<ExplicitTurn::MovementTurnProfile> explicitTurnProfiles;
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
    bool controllerHistory = false;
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
    if (name == "start.distance") return true;
    static const std::unordered_set<std::string> names{
        "predict.velocity", "predict.current", "predict.facing", "path.position",   "path.target",       "path.heading",
        "probe.position",   "probe.heading",   "history.position", "history.heading", "movement.velocity", "traversal.rules",
        "traversal.request", "stop.entry", "start.distance", "pivot.motion"};
    return names.contains(name);
}

/// Reads `node`'s parameters. Returns a problem, or empty on success.
[[nodiscard]] std::string ReadSettings(const std::vector<NodeSetting>& nodeSettings, const SearchSettings& defaults, Settings& out) {
    Settings settings;
    const auto mode = std::ranges::find(nodeSettings, std::string{"movement.input"}, &NodeSetting::name);
    if (mode != nodeSettings.end()) {
        if (mode->kind != SettingKind::Text || (!mode->text.empty() && mode->text != "Manual" &&
            mode->text != "Auto (Player Controller)")) return "Choose Manual or Auto (Player Controller) for Movement Input";
        settings.automatic = mode->text == "Auto (Player Controller)";
    }
    if (settings.automatic) {
        if (const auto choice=std::ranges::find(nodeSettings,std::string{"turn.preset"},&NodeSetting::name);choice!=nodeSettings.end()) {
            if (choice->kind!=SettingKind::Text || choice->text.size()>kMaximumTurnPresetId)
                return "Choose a named Turn Profile or Legacy node settings";
            if (choice->text!=kLegacyTurnPreset) settings.turnPreset=choice->text;
        }
    }
    std::string autoStart, autoStartCurve, autoStop, autoStopCurve, autoLeft, autoRight;
    double autoRelease = .42, autoEnter = 60, autoRearm = 35, autoMaximum = 120, autoRate = 2;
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
        if (name == "movement.input") continue;
        if (name == "motion.context") {
            if (!isBool) return "Database movement matching must be a switch";
            settings.databaseMotion=settings.automatic && parameter.value!=0.F;
            continue;
        }
        if (name == "history.controller") {
            if (!isBool) return "Controller trajectory history must be a switch";
            settings.controllerHistory=settings.automatic && parameter.value!=0.F;
            continue;
        }
        if (!settings.turnPreset.empty() &&
            (name=="auto.left" || name=="auto.right" || name=="auto.release" ||
             name=="auto.enter" || name=="auto.rearm" || name=="auto.maximum")) continue;
        if (name.starts_with("turn.")) {
            if (!settings.automatic || !settings.turnPreset.empty() || name=="turn.preset") continue;
            if (name == "turn.walk" || name == "turn.run" || name == "turn.sprint") {
                const auto gait = name == "turn.walk" ? "Walk" : name == "turn.run" ? "Run" : "Sprint";
                if (!isText || !AppendTurnProfiles(parameter.text,gait,settings.turnProfiles))
                    return std::string(gait) + " turn profile: check angle/speed bounds, overlap, clip IDs, plant/release times and optional distance curves";
            } else if (name == "turn.rearSide") {
                if (!isText || (parameter.text != "Left" && parameter.text != "Right" && !parameter.text.empty()))
                    return "Rear seam side must be Left or Right";
                settings.rearRight = parameter.text == "Right";
            } else if (name == "turn.settle") {
                if (std::string bad = needFloat(0.F,1.F); !bad.empty()) return bad;
                settings.turnSettle = parameter.value;
            } else if (name == "turn.rearm" || name == "turn.seam" || name == "turn.rate") {
                const float lo = name == "turn.rate" ? .01F : 0.F;
                const float hi = name == "turn.rearm" ? 90.F : name == "turn.seam" ? 30.F : 16.F;
                if (std::string bad = needFloat(lo,hi); !bad.empty()) return bad;
                if (name == "turn.rearm") settings.turnRearm=parameter.value;
                else if (name == "turn.seam") settings.turnSeam=parameter.value;
                else settings.turnRate=parameter.value;
            } else return "Unknown movement turn setting";
            continue;
        }
        if (name.starts_with("auto.")) {
            if (!settings.automatic) continue; // switching to Manual leaves authored Auto values intact
            if (name == "auto.start" || name == "auto.startCurve" || name == "auto.stop" || name == "auto.stopCurve" ||
                name == "auto.left" || name == "auto.right") {
                if (!isText) return needText();
                auto& out = name == "auto.start" ? autoStart : name == "auto.startCurve" ? autoStartCurve :
                    name == "auto.stop" ? autoStop : name == "auto.stopCurve" ? autoStopCurve :
                    name == "auto.left" ? autoLeft : autoRight;
                out = parameter.text;
            } else {
                if (std::string bad = needFloat(0.0F,150.0F); !bad.empty()) return bad;
                if (name == "auto.release") autoRelease = parameter.value;
                else if (name == "auto.enter") autoEnter = parameter.value;
                else if (name == "auto.rearm") autoRearm = parameter.value;
                else if (name == "auto.maximum") autoMaximum = parameter.value;
                else if (name == "auto.rate") autoRate = parameter.value;
                else if (name == "auto.minSpeed") settings.autoMinSpeed = parameter.value;
                else if (name == "auto.stopTolerance") settings.autoStopTolerance = parameter.value;
                else return "Unknown auto movement setting";
            }
            continue;
        }
        if (settings.automatic && (name == "stop.entry" || name == "start.distance" || name == "pivot.motion" ||
            (name.starts_with("predict.") && name != "predict.halflife") || name.starts_with("path.") ||
            name == "movement.velocity")) continue;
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
        } else if (name == "start.distance") {
            problem = needText();
            if (problem.empty()) {
                settings.startDistance = StartDistanceSettings::Parse(parameter.text);
                if (!settings.startDistance) {
                    problem = "Movement Start needs clip ID; distance parameter; max rate; increasing seconds:metres pairs from 0:0";
                }
            }
        } else if (name == "playbackSpeed") {
            problem = needFloat(0.01F, 16.0F);
            settings.playbackSpeed = parameter.value;
        } else if (name == "stop.entry") {
            problem = needText();
            if (problem.empty()) {
                settings.stopEntry = StopDistanceEntry::Parse(parameter.text);
                if (!settings.stopEntry) {
                    problem = "Stop entry needs clip ID; distance parameter; increasing seconds:decreasing metres, ending at 0";
                }
            }
        } else if (name == "pivot.motion") {
            problem = needText();
            if (problem.empty()) {
                std::string_view text = ExplicitTurn::TurnFields::Trim(parameter.text);
                const auto startSep = text.find(';');
                if (startSep != std::string_view::npos && ExplicitTurn::TurnFields::Trim(text.substr(0,startSep)) == "profiles") {
                    text.remove_prefix(startSep+1);
                    if (!ExplicitTurn::ParseMovementTurnSetup(text,settings.explicitTurnInputs,settings.explicitTurnProfiles)) {
                        problem = "Movement Turn profiles need valid input, gait and non-overlapping angle/speed windows";
                    }
                } else {
                    settings.movementPivot = MovementPivot::Parse(parameter.text);
                    if (!settings.movementPivot) {
                        problem = "Movement Pivot needs current; intent; grounded; left clip; right clip; release seconds; minimum speed; enter angle; rearm angle; max angle";
                    }
                }
            }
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
    if (settings.controllerHistory && !settings.historyPosition.empty())
        return "Choose either controller path history or a history.position parameter";
    if (!settings.explicitTurnProfiles.empty()) {
        if (settings.traversalOnly || !settings.traversalRules.empty()) {
            return "Movement Turn profiles belong on a locomotion Pose Search node";
        }
        for (const auto& p : settings.explicitTurnProfiles) {
            if (settings.explicitTurnInputs->rearm >= p.minAngle) return "Turn rearm must be below every profile's minimum angle";
            if ((settings.startDistance && p.HasClip(settings.startDistance->clip)) ||
                (settings.stopEntry && p.HasClip(settings.stopEntry->clip))) {
                return "Turn clips must be distinct from Movement Start and Stop clips";
            }
        }
    }
    if (settings.historyPosition.empty() && !settings.historyHeading.empty()) {
        return "\"history.heading\" needs \"history.position\"";
    }
    if (settings.automatic) {
        if (!settings.router.empty() || settings.traversalOnly || !settings.traversalRules.empty())
            return "Movement Auto needs one locomotion pose database, not a router or traversal search";
        if (settings.autoMinSpeed < .05F || settings.autoMinSpeed > 30.F ||
            settings.autoStopTolerance < .001F || settings.autoStopTolerance > .05F ||
            autoRate < .01 || autoRate > 16) return "Check the Auto movement threshold, stop tolerance and rate cap";
        if (!autoStart.empty()) {
            if (autoStartCurve.empty()) return "Movement Start needs its authored distance curve";
            const auto curve = StartDistanceProfile::Parse(autoStartCurve);
            if (!curve) return "Movement Start curve must increase from 0:0";
            settings.startDistance = StartDistanceSettings{autoStart,{},autoRate,*curve};
        }
        if (!autoStop.empty()) {
            if (autoStopCurve.empty()) return "Movement Stop needs its authored distance curve";
            const auto curve = StopDistanceProfile::Parse(autoStopCurve);
            if (!curve) return "Movement Stop curve must decrease to zero";
            settings.stopEntry = StopDistanceEntry{autoStop,{},*curve,autoRate};
        }
        for (const auto& profile : settings.turnProfiles) {
            if (settings.turnRearm >= profile.minAngle)
                return "Turn rearm angle must be lower than every assigned turn angle";
            if ((settings.startDistance && profile.HasClip(settings.startDistance->clip)) ||
                (settings.stopEntry && profile.HasClip(settings.stopEntry->clip)))
                return "Turn clips must be separate from the Movement Start and Stop clips";
        }
        if (settings.turnPreset.empty() && settings.turnProfiles.empty() && (!autoLeft.empty() || !autoRight.empty())) {
            if (autoLeft.empty() || autoRight.empty()) return "Movement Pivot needs both left and right clips";
            if (autoLeft == autoRight || autoRelease < .05 || autoRelease > 5 || autoEnter < 30 ||
                autoRearm >= autoEnter || autoEnter >= autoMaximum || autoMaximum > 150)
                return "Check the distinct Pivot clips, release time and angle thresholds";
            settings.movementPivot = MovementPivot{{},{},{},autoLeft,autoRight,autoRelease,settings.autoMinSpeed,
                autoEnter,autoRearm,autoMaximum};
        }
    }
    if (settings.movementPivot) {
        if (settings.traversalOnly || !settings.traversalRules.empty()) {
            return "Movement Pivot belongs on a locomotion Pose Search node, not a traversal search";
        }
        if ((settings.startDistance && settings.movementPivot->IsPivot(settings.startDistance->clip)) ||
            (settings.stopEntry && settings.movementPivot->IsPivot(settings.stopEntry->clip))) {
            return "Movement Pivot clips must be different from the Movement Start and Movement Stop clips";
        }
    }
    if (settings.startDistance && (settings.traversalOnly || !settings.traversalRules.empty())) {
        return "Run Start distance matching belongs on a locomotion Pose Search node, not a traversal search";
    }
    if (settings.startDistance && settings.stopEntry && settings.startDistance->clip == settings.stopEntry->clip) {
        return "Run Start and Run Stop must name different clips";
    }
    if (settings.stopEntry && (settings.traversalOnly || !settings.traversalRules.empty())) {
        return "Run Stop entry matching belongs on a locomotion Pose Search node, not a traversal search";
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

[[nodiscard]] std::string ResolveTurnPreset(Settings& settings, const LibraryEntry& entry) {
    if (settings.turnPreset.empty()) return {};
    settings.turnProfiles.clear();
    const auto preset=std::ranges::find(entry.turnPresets,settings.turnPreset,&TurnPreset::id);
    if (preset==entry.turnPresets.end()) return "Turn Profile \"" + settings.turnPreset + "\" is missing from this database";
    std::vector<MovementTurnProfile> profiles;
    if (!DecodeTurnPreset(*preset,profiles)) return "The selected Turn Profile is invalid";
    for (const auto& p : profiles)
        if ((settings.startDistance && p.HasClip(settings.startDistance->clip)) ||
            (settings.stopEntry && p.HasClip(settings.stopEntry->clip)))
            return "Turn Profile clips must be separate from Movement Start and Stop clips";
    settings.turnProfiles=std::move(profiles);
    settings.turnRearm=preset->rearm;settings.turnSeam=preset->seam;settings.turnRate=preset->rate;
    settings.turnSettle=static_cast<float>(preset->settle);settings.rearRight=preset->rearRight;
    return {};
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
    if (settings.automatic) {
        const auto checkClip = [&](std::string_view name, double seconds, std::string_view label) -> std::string {
            for (std::size_t i = 0; i < entry.database->Clips().size(); ++i) {
                const auto& clip = entry.database->Clips()[i];
                if (clip.id != name) continue;
                const auto first = entry.clipFirstRow[i], end = entry.clipEndRow[i];
                if (clip.looping || clip.mirrored || clip.speed != 1.F || end <= first ||
                    seconds > entry.database->Sample(end-1).time + 1e-6 || entry.clipGuids[i] == 0U)
                    return std::string(label) + ": choose a non-looping in-place clip that covers its authored timing";
                return {};
            }
            return std::string(label) + ": clip not found in this pose database";
        };
        if (settings.startDistance)
            if (auto why = checkClip(settings.startDistance->clip, settings.startDistance->profile.EndSeconds(),"Movement Start"); !why.empty())
                return why;
        if (settings.stopEntry)
            if (auto why = checkClip(settings.stopEntry->clip, settings.stopEntry->profile.EndSeconds(),"Movement Stop"); !why.empty())
                return why;
        if (settings.movementPivot)
            for (const auto& clip : {settings.movementPivot->left,settings.movementPivot->right})
                if (auto why = checkClip(clip, settings.movementPivot->releaseSeconds,"Movement Pivot"); !why.empty())
                    return why;
        for (const auto& profile : settings.turnProfiles)
            for (const auto& id : {profile.left,profile.right})
                if (auto why = checkClip(id,profile.release,profile.gait+" turn"); !why.empty()) return why;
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
        std::string text;
        if (m_settings.automatic) {
            text = m_auto.valid ? "Auto: Player Controller detected" :
                "Auto: waiting for a supported stock Player physics step";
            if (!m_settings.startDistance && !m_settings.stopEntry && !m_settings.movementPivot && m_settings.turnProfiles.empty())
                text += m_settings.controllerHistory ? " (generating the controller trajectory)" :
                    " (no movement clips selected)";
        }
        if (!m_turnPresetProblem.empty()) {
            if (!text.empty()) text += " | ";
            text += m_turnPresetProblem;
        }
        if (m_decision.reason == PoseSearchReason::None) return text;
        if (!text.empty()) text += " | ";
        text += PoseSearchReasonName(m_decision.reason);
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
        if (m_settings.automatic) return StepAutomatic(context);
        const auto& start = m_settings.startDistance;
        const auto& stop = m_settings.stopEntry;
        const bool followStop = stop && stop->maxFollowRate > 0.0;
        if ((!start && !followStop) || !context.supportsRateOnly) {
            m_clock = {};
            return Choose(context);
        }
        if (!std::isfinite(context.deltaSeconds) || context.deltaSeconds <= 0.0F) return std::nullopt;

        const auto read = [&](const std::string& parameter) -> std::optional<double> {
            double distance = -1.0;
            if (!context.numberParameter || !context.numberParameter(parameter, distance) ||
                !std::isfinite(distance) || distance < 0.0) return std::nullopt;
            return distance;
        };
        if (m_clock.clip != 0U && context.playingClip != m_clock.clip) m_clock = {};
        auto selected = Choose(context);

        if (selected && selected->clip != m_clock.clip) {
            m_clock = {};
            if (selected->loop || (context.playing && context.playingClip == selected->clip) ||
                !m_entry || m_chosenClip < 0) return selected;
            const bool stopping = followStop && m_decision.clipId == stop->clip;
            const bool starting = start && m_decision.clipId == start->clip;
            if (!stopping && !starting) return selected;
            const auto index = static_cast<std::size_t>(m_chosenClip);
            const auto first = m_entry->clipFirstRow[index];
            const auto end = m_entry->clipEndRow[index];
            const auto& database = *m_entry->database;
            const auto& clip = database.Clips()[index];
            const double lastSample = end > first ? static_cast<double>(database.Sample(end - 1U).time) * clip.speed : 0.0;
            const double endSeconds = stopping ? stop->profile.EndSeconds() : start->profile.EndSeconds();
            const auto distance = read(stopping ? stop->parameter : start->distance);
            if (!distance || clip.mirrored || endSeconds > lastSample + 1e-6) return selected;
            const auto target = stopping ? stop->profile.EntrySeconds(*distance)
                                         : std::optional<double>{start->profile.SecondsAt(*distance)};
            if (!target || *target >= endSeconds) return selected;
            // A start always samples zero first, even when animation or database
            // loading was late. Bounded catch-up crosses notifications in order.
            // A stop intentionally enters at the appropriate authored phase.
            selected->timeSeconds = stopping ? *target : 0.0;
            m_clock = {selected->clip, selected->speed, *distance, selected->timeSeconds, stopping};
            selected->speed = 0.0F;
            return selected;
        }
        if (m_clock.clip == 0U) return selected;

        const auto rate = [&](float speed) { return Playback{m_clock.clip, 0.0, speed, false, 0.0F, true}; };
        const bool stopping = m_clock.stopping;
        const auto value = read(stopping ? stop->parameter : start->distance);
        const double endSeconds = stopping ? stop->profile.EndSeconds() : start->profile.EndSeconds();
        const bool discontinuity = context.deltaSeconds > 0.25F || !std::isfinite(context.playingTimeSeconds) ||
                                   context.playingTimeSeconds + 1e-6 < m_clock.lastTime;
        const auto target = !value ? std::nullopt :
            stopping ? stop->profile.EntrySeconds(*value) : std::optional<double>{start->profile.SecondsAt(*value)};
        if (!target || discontinuity || (!stopping && *value + 1e-6 < m_clock.lastDistance) ||
            context.playingTimeSeconds + 1e-6 >= endSeconds) {
            auto release = rate(m_clock.nominalRate);
            m_clock = {};
            return release;
        }
        m_clock.lastTime = context.playingTimeSeconds;
        m_clock.lastDistance = *value;
        // When a fresh brake prediction grows, hold rather than rewinding
        // the stop pose or crossing foot-contact notifies a second time.
        const auto speed = std::clamp((*target - context.playingTimeSeconds) / context.deltaSeconds,
                                      0.0, stopping ? stop->maxFollowRate : start->maxRate);
        return rate(static_cast<float>(speed));
    }

private:
    struct DistanceClock final {
        ClipGuid clip = 0;
        float nominalRate = 1.0F;
        double lastDistance = 0.0;
        double lastTime = 0.0;
        bool stopping = false;
    };
    DistanceClock m_clock{};

    struct PivotClock final {
        ClipGuid active = 0;
        bool armed = true;
        double seconds = 0.0;
        double lastTime = 0.0;
        double limit = 0.0;
    };
    PivotClock m_pivot{};
    struct TurnClock final {
        ClipGuid clip = 0;
        double plant = 0, release = 0, elapsed = 0, lastTime = 0, limit = 0, progress = 0, speed = 0;
        Math::Vector3 approach{}, exit{};
        std::optional<StartDistanceProfile> travel;
        bool armed = true;
        bool limitedRate = false;
    };
    TurnClock m_turn{};

    enum class AutoAction { None, Start, Stop };
    struct AutoState final {
        ControllerMotion previous{};
        Math::Vector3 approach{}, brakeApproach{};
        bool turnContinuous = false;
        Math::Vector3 axis{};
        double startDistance = 0, elapsed = 0;
        AutoAction pending = AutoAction::None, active = AutoAction::None;
        bool valid = false;
        bool hasIntent = false;
        bool enteringStart = false, enteringStop = false;
    };
    AutoState m_auto{};
    struct DirectionIntent final {
        Math::Vector3 reference{};
        Math::Vector3 candidate{};
        float held = 0.F;
        bool ready = false;
        Math::Vector3 cutApproach{};
    } m_direction{};
    // A committed turn wakes one search, not one per frame. Compare world
    // directions (not a changing facing basis), with a small time gate so a
    // single noisy input sample does not break the normal switch hysteresis.
    static bool SameHeading(const Math::Vector3& a,const Math::Vector3& b,double cosine) noexcept {
        return DotXZ(a,b) >= cosine*Speed(a)*Speed(b);
    }

    static constexpr double kCommitHeadingCos = .866025403784; // 30 degrees
    void TrackDirection(const ControllerMotion& m,bool safe) noexcept {
        constexpr double kConfirmCos = .965925826289; // confirmation within 15 degrees
        constexpr float kConfirmSeconds = .025F;
        if (!m_settings.databaseMotion || !safe || m.braking || Speed(m.desired)<=m_settings.autoMinSpeed) {
            m_direction={};
            return;
        }
        if (Speed(m_direction.reference)==0. || SameHeading(m_direction.reference,m.desired,kCommitHeadingCos)) {
            if (Speed(m_direction.reference)==0.) m_direction.reference=m.desired;
            m_direction.candidate={};
            m_direction.held=0.F;
            m_direction.ready=false;
            m_direction.cutApproach={};
            return;
        }
        if (Speed(m_direction.candidate)==0. || !SameHeading(m_direction.candidate,m.desired,kConfirmCos)) {
            m_direction.candidate=m.desired;
            m_direction.held=0.F;
            m_direction.ready=false;
            // A fast change needs the approach before the controller starts
            // steering. Gradual steering still uses the ordinary path.
            m_direction.cutApproach =
                Speed(m_auto.previous.desired)>m_settings.autoMinSpeed &&
                !SameHeading(m_auto.previous.desired,m.desired,kCommitHeadingCos) ?
                m_auto.previous.actual : Math::Vector3{};
        }
        m_direction.held+=std::min(m.seconds,kConfirmSeconds * .75F);
        m_direction.ready=m_direction.held>=kConfirmSeconds;
    }

    void ConsumeDirection() noexcept {
        m_direction={m_auto.previous.desired,{},0.F,false};
    }
    // Conditions live on the database's clip rules. Transition candidates are never
    // available to the normal locomotion search; use the same frame scorer only
    // after Player Controller supplies a trustworthy motion phase or motion edge.
    enum class ContextPhase { Start = 4, Stop = 5, Pivot = 6 };
    struct GroundContextClock final {
        ClipGuid clip = 0U;
        ContextPhase phase = ContextPhase::Start;
        double end = 0.;
        Math::Vector3 exit{};
        Math::Vector3 approach{};
        float wait = 0.F;
        bool played = false;
    } m_groundContext;
    bool m_contextPivotArmed = true;
    double m_contextPivotRearm = 0.;
    bool m_contextSettle = false;
    void ClearGroundContext() {
        if (m_groundContext.clip) m_sinceSearch=m_settings.searchInterval;
        m_groundContext={};
    }
    static bool IsContextClip(const LibraryEntry& entry,std::size_t clip) {
        return clip<entry.clipRequirements.size() && std::ranges::any_of(entry.clipRequirements[clip],
            [](const MovementCondition& condition){return condition.parameter=="motion.phase";});
    }

    // A signed pivot angle cannot distinguish a forward-to-back take
    // from a backward-to-forward or lateral-to-lateral take. If the index
    // provides a moving entry, require it to approach from the same broad
    // direction. Do not guess from clip names or near-stationary entries.
    bool PivotApproachMatches(const LibraryEntry& entry, std::size_t clip,
                              std::span<float> scratch, const Math::Vector3& worldApproach) const {
        const auto& db = *entry.database;
        const auto approach = Local(m_auto.previous, worldApproach);
        const auto approachSpeed = Speed(approach);
        if (approachSpeed < m_settings.autoMinSpeed ||
            !db.ReadRow(entry.clipFirstRow[clip], scratch)) return true;
        for (const auto& span : entry.spans) {
            if (span.kind != ChannelKind::RootVelocity || span.dimensions != 3U) continue;
            const auto& channels = db.Schema().channels;
            const auto channel = std::ranges::find(channels, span.channelId, &FeatureChannel::id);
            if (channel == channels.end() || span.offsetIndex >= channel->offsetsSeconds.size() ||
                std::abs(channel->offsetsSeconds[span.offsetIndex]) > 1.e-6F) continue;
            const auto decode = [&](std::uint32_t i) {
                const auto d = db.Dimension(i);
                return d.weight > 0.F ? scratch[i] * d.std / d.weight + d.mean : 0.F;
            };
            const Math::Vector3 authored{decode(span.firstDimension),0.F,decode(span.firstDimension+2U)};
            const double speed = Speed(authored);
            if (std::isfinite(speed) && speed >= m_settings.autoMinSpeed &&
                DotXZ(authored, approach) < .5 * speed * approachSpeed) return false;
        }
        return true;
    }

    struct StopContactSignal {
        std::int32_t index = -1;
        float scale = 0.F, bias = 0.F, horizon = 0.F;
    };
    using StopContactSignals = std::array<StopContactSignal,4>;

    static StopContactSignals ReadStopSignals(const LibraryEntry& entry) {
        StopContactSignals out{};
        const auto& db=*entry.database;
        constexpr std::array<std::string_view,4> names{
            "FootPlant_L","FootRelease_L","FootPlant_R","FootRelease_R"};
        for (const auto& span : entry.spans) {
            if (span.kind!=ChannelKind::TimeToMarker || span.dimensions!=1U) continue;
            const auto& channels=db.Schema().channels;
            const auto c=std::ranges::find(channels, span.channelId, &FeatureChannel::id);
            if (c==channels.end() || span.offsetIndex>=c->offsetsSeconds.size() ||
                std::abs(c->offsetsSeconds[span.offsetIndex])>1.e-6F || !(c->horizon>0.F)) continue;
            const auto signal=std::ranges::find(names,c->signal);
            if (signal==names.end()) continue;
            const auto dim=db.Dimension(span.firstDimension);
            if (dim.weight<=0.F) continue;
            // Undo standardization and the channel weight. Compare seconds,
            // not normalized values, even if plant/release horizons differ.
            auto& dst=out[static_cast<std::size_t>(signal-names.begin())];
            if (dst.index>=0) continue;
            dst={static_cast<std::int32_t>(span.firstDimension),
                 dim.std/dim.weight*c->horizon,dim.mean*c->horizon,c->horizon};
        }
        return out;
    }

    static std::array<int,2> StopContactPhase(const StopContactSignals& channels,std::span<const float> row,float releaseGrace=0.F) {
        std::array<int,2> result{-1,-1};
        const auto at=[&](const StopContactSignal& c) {
            const auto seconds=row[static_cast<std::size_t>(c.index)]*c.scale+c.bias;
            return seconds>=c.horizon-1.e-4F ? std::numeric_limits<float>::infinity() : std::max(seconds,0.F);
        };
        for (std::size_t side=0;side<result.size();++side) {
            const auto& plant=channels[side*2U];
            const auto& release=channels[side*2U+1U];
            if (plant.index<0 || release.index<0) continue;
            const auto p=at(plant), r=at(release);
            if (p==r || std::isnan(p) || std::isnan(r)) continue;
            // Through the next release the foot is down; through the next
            // plant it is in swing. Exactly on an event use its new state.
            result[side]=p<=1.e-4F ? 1 : r<=1.e-4F ? 0 : r<p ? 1 : 0;
            // If the outgoing support is about to lift, do not require the
            // new clip to keep that foot down through the handoff.
            if (result[side]==1 && r<releaseGrace) result[side]=-1;
        }
        return result;
    }

    struct PivotReselection {
        Math::Vector3 approach{};
        ClipGuid exclude = 0U;
    };

    std::optional<Playback> MatchContext(const StepInput& context,const LibraryEntry& entry,ContextPhase phase,
                                         double angle=0.,
                                         std::optional<PivotReselection> pivotReselection={}) {
        const auto& db=*entry.database;
        const auto& motion=m_auto.previous;
        const auto phaseValue=static_cast<double>(phase);
        const auto approach=pivotReselection ? pivotReselection->approach : m_auto.approach;
        const double desiredSpeed=!motion.braking ? Speed(motion.desired) : 0.;
        const double speed=phase==ContextPhase::Start ? desiredSpeed : Speed(approach);
        std::vector<std::uint8_t> allowed(db.Clips().size(),0U);
        bool haveCandidates=false;
        bool haveWindow=false;
        std::vector<std::optional<std::pair<double,double>>> entryWindows(allowed.size());
        std::vector<float> entryMotion(phase==ContextPhase::Pivot ? db.Dimensions() : 0U);
        for (std::size_t i=0;i<allowed.size();++i) {
            const auto& clip=db.Clips()[i];
            if (!IsContextClip(entry,i) || !entry.clipGuids[i] || clip.mirrored ||
                (pivotReselection && entry.clipGuids[i]==pivotReselection->exclude) ||
                clip.looping ||
                entry.clipEndRow[i]<=entry.clipFirstRow[i]+1U) continue;
            if (phase==ContextPhase::Pivot && !std::ranges::any_of(entry.clipRequirements[i],
                [](const MovementCondition& c){return c.parameter=="motion.angle";})) continue;
            const bool accepts=std::ranges::all_of(entry.clipRequirements[i],[&](const MovementCondition& c){
                double value=0;
                if (c.parameter=="motion.phase") value=phaseValue;
                else if (c.parameter=="motion.intent") {
                    value=desiredSpeed>=m_settings.autoMinSpeed ? 1. : 0.;
                } else if (c.parameter=="motion.actualSpeed") {
                    value=Speed(motion.actual);
                } else if (c.parameter=="motion.entry") {
                    if (c.min<0.F || c.max<c.min) return false;
                    auto& window=entryWindows[i];
                    if (window) {
                        window->first=std::max(window->first,c.min);
                        window->second=std::min(window->second,c.max);
                    } else window=std::pair{c.min,c.max};
                    return window->first<=window->second;
                } else if (c.parameter=="motion.angle") {
                    if (phase!=ContextPhase::Pivot) return false;
                    value=angle;
                } else if (c.parameter=="motion.fromYaw" || c.parameter=="motion.toYaw") {
                    const bool from=c.parameter=="motion.fromYaw";
                    if (phase!=ContextPhase::Pivot && !(from && phase==ContextPhase::Stop)) return false;
                    const auto axis=Local(motion,from ? approach : motion.desired);
                    if (Speed(axis)<m_settings.autoMinSpeed) return false;
                    // Compare in character space. Let bands cross the rear
                    // seam (e.g. 155..205) without duplicating a database clip.
                    const double centre=(static_cast<double>(c.min)+c.max)*.5;
                    const double yaw=std::atan2(axis.x,axis.z)*180.0/std::numbers::pi;
                    value=centre+std::remainder(yaw-centre,360.0);
                } else if (c.parameter=="motion.speed") value=speed;
                else if (!context.numberParameter || !context.numberParameter(c.parameter,value)) return false;
                // Half-open speed bands avoid two matches at the
                // authored speed boundary. A single value stays exact.
                const bool band=(c.parameter=="motion.speed" || c.parameter=="motion.actualSpeed") && c.min<c.max;
                return std::isfinite(value) && value>=c.min && (band ? value<c.max : value<=c.max);
            });
            if (accepts && (phase!=ContextPhase::Pivot || PivotApproachMatches(entry,i,entryMotion,approach))) {
                allowed[i]=1U; haveCandidates=true; haveWindow|=entryWindows[i].has_value();
            }
        }
        if (!haveCandidates) return std::nullopt;

        std::vector<float> query(db.Dimensions());
        auto previous=m_chosenClip;
        if (previous<0 || static_cast<std::size_t>(previous)>=entry.clipGuids.size() ||
            entry.clipGuids[previous]!=context.playingClip) previous=entry.ClipOf(context.playingClip);
        std::int64_t continuing=-1;
        if (previous>=0 && std::isfinite(context.playingTimeSeconds)) {
            continuing=entry.NearestRow(static_cast<std::uint32_t>(previous),
                context.playingTimeSeconds/db.Clips()[previous].speed);
            if (continuing>=0 && !db.ReadRow(static_cast<std::uint32_t>(continuing),query)) return std::nullopt;
        }
        const auto stopSignals=phase==ContextPhase::Stop ? ReadStopSignals(entry) : StopContactSignals{};
        const auto outgoingContact=StopContactPhase(stopSignals,query,
            std::clamp(2.F*context.deltaSeconds,.02F,.05F));
        const bool matchStopContact=continuing>=0 && (outgoingContact[0]>=0 || outgoingContact[1]>=0);
        std::string notes;
        FillBound(entry,context,query,notes);
        if (phase==ContextPhase::Pivot) for (const auto& span : entry.spans) {
            if (span.kind!=ChannelKind::FacingAngle || span.dimensions!=1U) continue;
            const auto& channels=db.Schema().channels;
            const auto channel=std::ranges::find(channels,span.channelId,&FeatureChannel::id);
            if (channel==channels.end() || span.offsetIndex>=channel->offsetsSeconds.size() ||
                channel->offsetsSeconds[span.offsetIndex]<=0.F ||
                std::ranges::any_of(m_settings.bindings,[&](const auto& b){ return b.first==span.channelId; })) continue;
            const auto dim=db.Dimension(span.firstDimension);
            query[span.firstDimension]=(static_cast<float>(angle*std::numbers::pi/180.)-dim.mean)/dim.std*dim.weight;
        }
        SearchQuery request;
        request.features=query;
        request.k=m_settings.candidates;
        request.normalized=true;
        request.filter=m_filter;
        request.filter.allowedClips=allowed;
        std::array<SearchHit,Native::kMaximumNeighbours> hits{};
        ++m_searches;
        SearchOutcome outcome;
        if (!haveWindow && !matchStopContact) {
            outcome=m_cache.Search(db,request,hits,m_frame);
        } else {
            // Contact entry windows are temporal, not clip-level filters. Only
            // scan the candidate interval; use the very same normalized score.
            // Keeping this out of the steady-state query also avoids extra work
            // on every ordinary locomotion tick.
            outcome.code=SearchCode::Ok;
            std::vector<float> row(query.size());
            int bestContactRank=std::numeric_limits<int>::max();
            for (std::size_t i=0;i<allowed.size();++i) {
                if (!allowed[i]) continue;
                const auto& clip=db.Clips()[i];
                auto first=entry.clipFirstRow[i];
                auto end=entry.clipEndRow[i]-(clip.looping?0U:1U);
                if (const auto window=entryWindows[i]) {
                    const auto near=entry.NearestRow(static_cast<std::uint32_t>(i),window->first/clip.speed);
                    if (near>=0) first=std::max(first,static_cast<std::uint32_t>(near));
                }
                for (auto at=first;at<end;++at) {
                    const auto sample=db.Sample(at);
                    if (const auto window=entryWindows[i]) {
                        const float time=sample.time*clip.speed;
                        if (time>window->second+1.e-6F) break;
                        if (time+1.e-6F<window->first) continue;
                    }
                    const auto& f=request.filter;
                    if ((sample.tags&f.requireAll)!=f.requireAll ||
                        (f.requireAny && !(sample.tags&f.requireAny)) || (sample.tags&f.forbid) ||
                        !db.ReadRow(at,row)) continue;
                    float distance=0.F;
                    for (std::size_t k=0;k<row.size();++k) {
                        const float delta=query[k]-row[k];
                        distance+=delta*delta;
                    }
                    int contactRank=0;
                    if (matchStopContact) {
                        const auto candidateContact=StopContactPhase(stopSignals,row);
                        for (std::size_t side=0;side<outgoingContact.size();++side) {
                            if (outgoingContact[side]<0) continue;
                            // Prefer a measured match, then unknown, then a
                            // known mismatch. Do not exclude any candidate:
                            // sparse packs still get a visual Stop.
                            if (candidateContact[side]<0) ++contactRank;
                            else if (outgoingContact[side]!=candidateContact[side]) contactRank+=2;
                        }
                    }
                    ++outcome.stats.rowsEvaluated;
                    if (!outcome.found || contactRank<bestContactRank ||
                        (contactRank==bestContactRank && distance<hits[0].distance)) {
                        hits[0]={at,distance};
                        bestContactRank=contactRank;
                        outcome.found=1U;
                    }
                }
            }
        }
        if (!outcome.IsOk()) return std::nullopt;
        for (std::uint32_t i=0;i<outcome.found;++i) {
            const auto hit=hits[i];
            const auto sample=db.Sample(hit.row);
            const auto& clip=db.Clips()[sample.clip];
            if (!clip.looping && hit.row+1U>=entry.clipEndRow[sample.clip]) continue;
            const double end=db.Sample(entry.clipEndRow[sample.clip]-1U).time*clip.speed;
            if (!(end>0.0)) continue;
            const auto guid=entry.clipGuids[sample.clip];
            m_groundContext={guid,phase,end,motion.desired,approach};
            if (phase==ContextPhase::Pivot) {
                m_contextPivotArmed=false;
                m_contextPivotRearm=std::min(m_settings.turnRearm,std::abs(angle)*.5);
            }
            m_auto.active=m_auto.pending=AutoAction::None;
            m_clock={};
            m_turn={};
            m_pivot={};
            m_chosenClip=static_cast<std::int32_t>(sample.clip);
            m_sinceSwitch=0;
            PoseSearchDecision decision;
            decision.reason=phase==ContextPhase::Pivot ? PoseSearchReason::MovementTurn : PoseSearchReason::BetterMatch;
            decision.row=hit.row;
            decision.timeSeconds=sample.time;
            decision.candidateCost=hit.distance;
            decision.candidatesConsidered=i+1;
            decision.rowsEvaluated=outcome.stats.rowsEvaluated;
            decision.fromCache=outcome.fromCache;
            decision.switched=true;
            decision.clipId=clip.id;
            decision.message=phase==ContextPhase::Start ? "database movement start" :
                phase==ContextPhase::Stop ? "database movement stop" : "database movement pivot";
            PublishDecision(std::move(decision),continuing,hit.row,true,query);
            Playback result{guid,sample.time*clip.speed,m_settings.playbackSpeed*clip.speed,clip.looping,
                            context.playingClip!=0U ? m_settings.blend : 0.F};
            if (context.supportsPoseSettle && result.fadeSeconds>0.F)
                result.poseSettle=true;
            return result;
        }
        return std::nullopt;
    }

    double ContextPivotAngle(const Math::Vector3& approach,const ControllerMotion& motion) const noexcept {
        const auto from=Local(motion,approach), to=Local(motion,motion.desired);
        const double angle=TurnSignedAngle(from.x,from.z,to.x,to.z);
        // Keep a stable side at the rear seam despite input noise.
        return std::abs(angle)>=180.-m_settings.turnSeam ?
            std::copysign(std::abs(angle),m_settings.rearRight ? 1. : -1.) : angle;
    }

    bool ApplyGroundContext(const StepInput& context,const LibraryEntry& entry,std::optional<Playback>& command) {
        m_contextSettle=false;
        if (!m_settings.databaseMotion) return false;
        const auto& motion=m_auto.previous;
        if (!m_auto.valid || !m_auto.turnContinuous || !motion.grounded || motion.blocked) {
            m_contextPivotArmed=true;
            ClearGroundContext();
            return false;
        }
        const bool intent=m_auto.hasIntent && Speed(motion.desired)>m_settings.autoMinSpeed;
        if (!intent) m_contextPivotArmed=true;

        if (m_groundContext.clip) {
            const auto phase=m_groundContext.phase;
            const bool current=context.playingClip==m_groundContext.clip && std::isfinite(context.playingTimeSeconds);
            const bool stillWanted=phase==ContextPhase::Stop ? !intent :
                intent && DotXZ(motion.desired,m_groundContext.exit)>0. &&
                !(phase==ContextPhase::Start && m_direction.ready);
            // A one-tick precursor may have started a different cut (for
            // example D before S+D). Confirm the intent before replanning.
            // The host keeps the visible blend until the new take is ready.
            // Keep the current take when no replacement matches; never rewind it.
            if (current && phase==ContextPhase::Pivot && intent && m_direction.ready &&
                context.playing && context.playingTimeSeconds<m_groundContext.end) {
                const auto exclude=m_groundContext.clip;
                const auto tryCut=[&](const Math::Vector3& approach) {
                    if (Speed(approach)<m_settings.autoMinSpeed) return false;
                    const double angle=ContextPivotAngle(approach,motion);
                    if (std::abs(angle)<=1.e-3) return false;
                    command=MatchContext(context,entry,ContextPhase::Pivot,angle,PivotReselection{approach,exclude});
                    return command.has_value();
                };
                // Once travel has reached the preceding exit, a second cut
                // approaches from there (not from the original forward run).
                // If travel hasn't caught up, retain the original-approach
                // retry used to recover from a one-tick precursor.
                const auto cut=m_direction.cutApproach;
                if (SameHeading(cut,m_groundContext.exit,kCommitHeadingCos) && tryCut(cut)) return true;
                if (tryCut(m_groundContext.approach)) return true;
                ConsumeDirection();
            }
            if (current && phase==ContextPhase::Pivot && context.playing && intent &&
                !m_direction.ready && Speed(m_direction.cutApproach)>=m_settings.autoMinSpeed &&
                context.playingTimeSeconds<m_groundContext.end) return true;
            if (current && stillWanted) {
                m_groundContext.played|=context.playing;
                if (context.playing && context.playingTimeSeconds<m_groundContext.end) return true;
                if (!m_groundContext.played) {
                    m_groundContext.wait+=motion.seconds;
                    if (m_groundContext.wait<.35F) return true;
                }
            }
            m_contextSettle=current && context.playing && context.supportsPoseSettle &&
                phase==ContextPhase::Pivot && !stillWanted && context.playingTimeSeconds<m_groundContext.end;
            ClearGroundContext();
        }
        if (m_auto.enteringStop) command=MatchContext(context,entry,ContextPhase::Stop);
        else if (intent && Speed(m_auto.approach)>=m_settings.autoMinSpeed) {
            const double angle=ContextPivotAngle(m_auto.approach,motion);
            if (!m_contextPivotArmed && std::abs(angle)<=m_contextPivotRearm) m_contextPivotArmed=true;
            if (m_direction.ready && Speed(m_direction.cutApproach)>=m_settings.autoMinSpeed) {
                const auto approach=m_direction.cutApproach;
                const double cut=ContextPivotAngle(approach,motion);
                if (std::abs(cut)>1.e-3)
                    command=MatchContext(context,entry,ContextPhase::Pivot,cut,
                        PivotReselection{approach,context.playingClip});
            }
            if (!command && m_contextPivotArmed && std::abs(angle)>1.e-3)
                command=MatchContext(context,entry,ContextPhase::Pivot,angle);
        }
        if (!command && m_auto.enteringStart)
            command=MatchContext(context,entry,ContextPhase::Start);
        return command.has_value();
    }

    static double DotXZ(const Math::Vector3& a,const Math::Vector3& b) noexcept {
        return static_cast<double>(a.x)*b.x + static_cast<double>(a.z)*b.z;
    }
    static double Speed(const Math::Vector3& v) noexcept { return std::hypot(v.x,v.z); }
    static Math::Vector3 Local(const ControllerMotion& m, const Math::Vector3& vector) noexcept {
        return {static_cast<float>(DotXZ(vector,m.right)),0.F,static_cast<float>(DotXZ(vector,m.forward))};
    }
    bool IsAutoClip(const std::string& id) const noexcept {
        return m_settings.automatic && ((m_settings.startDistance && m_settings.startDistance->clip == id) ||
            (m_settings.stopEntry && m_settings.stopEntry->clip == id) || m_namedTransitionClips.contains(id) ||
            std::ranges::any_of(m_settings.turnProfiles,[&](const auto& p) { return p.HasClip(id); }));
    }
    [[nodiscard]] std::optional<Playback> StepAutomatic(const StepInput& context) {
        if (!std::isfinite(context.deltaSeconds) || context.deltaSeconds <= 0.F) return std::nullopt;
        const auto& sample = context.controllerMotion;
        const auto finite = [](const Math::Vector3& v) {
            return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
        };
        const bool valid = sample && sample->sequence != 0 && sample->seconds > 0.F &&
            sample->seconds <= .25F && context.deltaSeconds <= .25F && finite(sample->actual) &&
            finite(sample->desired) && finite(sample->travel) && finite(sample->position) &&
            finite(sample->right) && finite(sample->forward) &&
            std::abs(Speed(sample->right)-1) < 1.e-3 && std::abs(Speed(sample->forward)-1) < 1.e-3 &&
            std::abs(DotXZ(sample->right,sample->forward)) < 1.e-3 &&
            std::isfinite(sample->remaining) && sample->remaining >= 0.F;
        if (valid && m_auto.valid && sample->source == m_auto.previous.source &&
            sample->sequence == m_auto.previous.sequence) return std::nullopt;
        const auto release = [&]() -> std::optional<Playback> {
            std::optional<Playback> cmd;
            if (m_clock.clip != 0U && m_clock.clip == context.playingClip && context.supportsRateOnly)
                cmd = Playback{m_clock.clip,0.0,m_clock.nominalRate,false,0.0F,true};
            m_clock = {};
            m_auto.active = AutoAction::None;
            m_sinceSearch = m_settings.searchInterval;
            return cmd;
        };
        if (!valid) {
            m_direction={};
            ClearGroundContext();
            m_contextPivotArmed=true;
            if (m_settings.controllerHistory && m_history) m_history->Clear();
            if (auto cmd = ReleaseProfiledTurn(context,true)) {
                m_auto = {};
                m_pivot = {};
                return cmd;
            }
            if (auto cmd = release()) {
                m_auto = {};
                m_pivot = {};
                return cmd;
            }
            m_auto = {};
            m_pivot = {};
            return Choose(context);
        }
        const auto& m = *sample;
        const bool intent = !m.braking;
        const Math::Vector3 residual{m.position.x-m_auto.previous.position.x-m.travel.x,0.F,
                                     m.position.z-m_auto.previous.position.z-m.travel.z};
        const bool continuous = m_auto.valid && m.source == m_auto.previous.source &&
            m.sequence == m_auto.previous.sequence + 1U && Speed(residual) < .01;
        if (!continuous && m_settings.controllerHistory && m_history) m_history->Clear();
        const bool safe = m.grounded && !m.blocked;
        const bool beforeSafe = continuous && m_auto.previous.grounded && !m_auto.previous.blocked;
        const bool enteringStart = safe && intent && beforeSafe && !m_auto.hasIntent &&
            Speed(m_auto.previous.actual) <= m_settings.autoMinSpeed && Speed(m.desired) > m_settings.autoMinSpeed;
        const bool enteringStop = safe && !intent && beforeSafe && m_auto.hasIntent &&
            Speed(m_auto.previous.actual) >= m_settings.autoMinSpeed;
        if (!continuous || !safe) {
            m_pivot = {};
            m_auto.pending = AutoAction::None;
        } else if (enteringStart || enteringStop) {
            m_auto.pending = enteringStart && m_settings.startDistance ? AutoAction::Start :
                enteringStop && m_settings.stopEntry ? AutoAction::Stop : AutoAction::None;
            if (enteringStart) {
                const auto inv = static_cast<float>(1.0/Speed(m.desired));
                m_auto.axis = {m.desired.x*inv,0.F,m.desired.z*inv};
                m_auto.startDistance = 0;
            }
        }
        if ((m_auto.pending == AutoAction::Start && !intent) ||
            (m_auto.pending == AutoAction::Stop && intent)) m_auto.pending = AutoAction::None;
        if (m_auto.pending == AutoAction::Start || m_auto.active == AutoAction::Start)
            m_auto.startDistance += std::max(0.0,DotXZ(m.travel,m_auto.axis));
        m_auto.approach = beforeSafe ? m_auto.previous.actual : Math::Vector3{};
        // Keep the measured approach that initiated an uninterrupted brake.
        // Releasing one key before pressing the opposite key can otherwise
        // drop below the profile's gait band before the new intent arrives.
        // Never reuse it after stopping, losing the floor, or starting again.
        if (!beforeSafe || !safe || Speed(m_auto.approach) <= m_settings.autoMinSpeed) {
            m_auto.brakeApproach = {};
        } else if (enteringStop) {
            m_auto.brakeApproach = m_auto.approach;
        } else if (intent && !m_auto.hasIntent && DotXZ(m_auto.approach,m_auto.brakeApproach) > 0.0) {
            m_auto.approach = m_auto.brakeApproach;
        }
        if (intent) m_auto.brakeApproach = {};
        m_auto.enteringStart=enteringStart;
        m_auto.enteringStop=enteringStop;
        m_auto.turnContinuous = beforeSafe && safe;
        if (!m_auto.turnContinuous) m_direction={};
        TrackDirection(m,m_auto.turnContinuous);
        m_auto.previous = m;
        m_auto.valid = true;
        m_auto.hasIntent = intent;
        if (!m_auto.turnContinuous)
            if (auto cmd = ReleaseProfiledTurn(context,true)) return cmd;
        if (m_auto.active != AutoAction::None) {
            const bool stopping = m_auto.active == AutoAction::Stop;
            m_auto.elapsed += m.seconds;
            const double end = stopping ? m_settings.stopEntry->profile.EndSeconds()
                                        : m_settings.startDistance->profile.EndSeconds();
            if (!safe || m_auto.elapsed > 4.0 * end || (!stopping && DotXZ(m.desired,m_auto.axis) <= 0.0) || !continuous || stopping == intent || !context.supportsRateOnly ||
                context.playingClip != m_clock.clip || !std::isfinite(context.playingTimeSeconds) ||
                context.playingTimeSeconds + 1e-6 < m_clock.lastTime) {
                if (auto cmd = release()) {
                    // Opposite keys do not always switch on the same fixed tick.
                    // A single neutral tick may have started Stop. Check the new
                    // intent now while the approach speed still describes the turn.
                    if (stopping && intent && safe && continuous && !m_settings.turnProfiles.empty()) {
                        if (const auto replacement = Choose(context); replacement && !replacement->rateOnly)
                            return replacement;
                    }
                    return cmd;
                }
                return Choose(context);
            }
            const auto& stop = m_settings.stopEntry;
            const auto& start = m_settings.startDistance;
            if (context.playingTimeSeconds + 1e-6 >= end) {
                if (auto cmd = release()) return cmd;
                return Choose(context);
            }
            const double distance = m.remaining <= m_settings.autoStopTolerance ? 0.0 : m.remaining;
            const auto target = stopping ? stop->profile.EntrySeconds(distance)
                : std::optional<double>{start->profile.SecondsAt(m_auto.startDistance)};
            if (!target) {
                if (auto cmd = release()) return cmd;
                return Choose(context);
            }
            m_clock.lastTime = context.playingTimeSeconds;
            const double cap = stopping ? stop->maxFollowRate : start->maxRate;
            return Playback{m_clock.clip,0.0,static_cast<float>(std::clamp(
                (*target-context.playingTimeSeconds)/context.deltaSeconds,0.0,cap)),false,0.F,true};
        }
        return Choose(context);
    }

    // Returning a rate-only release lets the host resume an interrupted animation
    // without leaving it frozen if ordinary search has no eligible fallback row.
    [[nodiscard]] std::optional<Playback> ReleaseProfiledTurn(const StepInput& context,bool reset) {
        std::optional<Playback> result;
        if (m_turn.limitedRate && m_turn.clip == context.playingClip && context.supportsRateOnly)
            result = Playback{m_turn.clip,0.0,m_settings.playbackSpeed,false,0.0F,true};
        if (m_turn.clip != 0U) m_sinceSearch = m_settings.searchInterval;
        const bool armed = reset || m_turn.armed;
        m_turn = {};
        m_turn.armed = armed;
        return result;
    }

    bool ApplyProfiledTurn(const StepInput& context,const LibraryEntry& entry,std::optional<Playback>& command) {
        if (m_settings.turnProfiles.empty()) return false;
        const auto& m = m_auto.previous;
        const double wantedSpeed = Speed(m.desired);
        const bool usable = m_auto.valid && m_auto.turnContinuous && m_auto.hasIntent &&
            wantedSpeed >= m_settings.autoMinSpeed && context.deltaSeconds > 0.F;
        if (m_turn.clip != 0U) {
            m_turn.elapsed += m.seconds;
            if (!usable || DotXZ(m.desired,m_turn.exit) <= 0 || context.playingClip != m_turn.clip ||
                !std::isfinite(context.playingTimeSeconds) || context.playingTimeSeconds + 1.e-6 < m_turn.lastTime ||
                context.playingTimeSeconds + 1.e-6 >= m_turn.release || m_turn.elapsed >= m_turn.limit) {
                command = ReleaseProfiledTurn(context,!m_auto.turnContinuous || !m_auto.hasIntent);
                return command.has_value();
            }
            m_turn.lastTime = context.playingTimeSeconds;
            if (m_turn.travel && context.supportsRateOnly) {
                // Sample real planar displacement once per continuous controller tick.
                // A rate command preserves the clip event clock and active foot markers.
                m_turn.progress += Speed(m.travel);
                const double target = m_turn.travel->SecondsAt(m_turn.progress);
                command = Playback{m_turn.clip,0.0,static_cast<float>(std::clamp(
                    (target-context.playingTimeSeconds)/context.deltaSeconds,
                    0.0,m_settings.turnRate)),false,0.F,true};
                return true;
            }
            if (m_turn.plant > 0 && context.supportsRateOnly) {
                const auto rate = [&](double speed) {
                    return Playback{m_turn.clip,0.0,static_cast<float>(speed),false,0.F,true};
                };
                // Run the authored approach against achieved braking, not the requested
                // speed. Only advance. Once at the plant, resume the authored push-off.
                const double brake = std::clamp(1.0-DotXZ(m.actual,m_turn.approach)/m_turn.speed,0.0,1.0);
                m_turn.progress=std::max(m_turn.progress,brake);
                if (context.playingTimeSeconds + 1.e-6 < m_turn.plant) {
                    command = rate(std::clamp((m_turn.plant*m_turn.progress-context.playingTimeSeconds)/
                        context.deltaSeconds,0.0,m_settings.turnRate));
                    return true;
                }
                if (m_turn.limitedRate) {
                    command = rate(m_settings.playbackSpeed);
                    m_turn.limitedRate = false;
                }
            }
            return true;
        }
        if (!usable) {
            if (!m_auto.hasIntent) m_turn.armed = true;
            return false;
        }
        const auto& source = m_auto.approach;
        const double approachSpeed = Speed(source);
        if (approachSpeed < m_settings.autoMinSpeed) return false;
        const auto from = Local(m,source), to = Local(m,m.desired);
        const auto signedAngle = TurnSignedAngle(from.x,from.z,to.x,to.z);
        const auto angle = std::abs(signedAngle);
        if (angle <= m_settings.turnRearm) m_turn.armed = true;
        // The host may still be entering a zero-rate brake clip: its ID is
        // valid even before the playing flag is raised. Do not eat the edge.
        if (!m_turn.armed || context.playingClip == 0U) return false;
        const auto profile = std::ranges::find_if(m_settings.turnProfiles,[&](const auto& p) {
            return p.Covers(angle,approachSpeed);
        });
        if (profile == m_settings.turnProfiles.end()) return false;
        const bool right = TurnUsesRight(signedAngle,m_settings.turnSeam,m_settings.rearRight);
        const std::string& requested = right ? profile->right : profile->left;
        const auto& database = *entry.database;
        for (std::size_t i=0;i<database.Clips().size();++i) {
            if (database.Clips()[i].id != requested) continue;
            const auto first = entry.clipFirstRow[i], end = entry.clipEndRow[i];
            if (end <= first || entry.clipGuids[i] == 0U || entry.clipGuids[i] == context.playingClip) return false;
            const auto row = database.Sample(first);
            if ((row.tags & m_filter.requireAll) != m_filter.requireAll ||
                (m_filter.requireAny && !(row.tags & m_filter.requireAny)) || (row.tags & m_filter.forbid)) return false;
            if (i < entry.clipRequirements.size() && !std::ranges::all_of(entry.clipRequirements[i],[&](const auto& req) {
                double value = 0;
                return context.numberParameter && context.numberParameter(req.parameter,value) &&
                    std::isfinite(value) && value >= req.min && value <= req.max;
            })) return false;
            m_turn.clip = entry.clipGuids[i];
            m_turn.armed = false;
            m_turn.plant = context.supportsRateOnly ? profile->plant : 0.0;
            m_turn.release = profile->release;
            m_turn.limit = std::max(.25, 3.0*profile->release/m_settings.playbackSpeed);
            m_turn.speed = approachSpeed;
            m_turn.approach = {static_cast<float>(source.x/approachSpeed),0.F,static_cast<float>(source.z/approachSpeed)};
            m_turn.exit = {static_cast<float>(m.desired.x/wantedSpeed),0.F,static_cast<float>(m.desired.z/wantedSpeed)};
            const auto& travel = right ? profile->rightTravel : profile->leftTravel;
            m_turn.travel = context.supportsRateOnly ? travel : std::nullopt;
            m_turn.limitedRate = m_turn.plant > 0 || m_turn.travel.has_value();
            m_chosenClip = static_cast<std::int32_t>(i);
            m_sinceSwitch = 0;
            PoseSearchDecision decision;
            decision.reason = PoseSearchReason::MovementTurn;
            decision.row = first;
            decision.clipId = requested;
            decision.switched = true;
            decision.message = profile->gait + (right ? " right " : " left ") +
                std::to_string(static_cast<int>(std::lround(angle))) + " degree turn";
            PublishDecision(std::move(decision),-1,first,false);
            command = Playback{m_turn.clip,0.0,m_turn.limitedRate ? 0.F : m_settings.playbackSpeed,false,m_settings.blend};
            return true;
        }
        return false;
    }

    [[nodiscard]] std::optional<Playback> BeginAutoDistance(const StepInput& context, const LibraryEntry& entry) {
        if (!context.supportsRateOnly || m_auto.pending == AutoAction::None) return std::nullopt;
        const bool stop = m_auto.pending == AutoAction::Stop;
        const auto& named = stop ? m_settings.stopEntry->clip : m_settings.startDistance->clip;
        const auto sample = m_auto.previous;
        const double distance = sample.remaining <= m_settings.autoStopTolerance ? 0.0 : sample.remaining;
        const auto& db = *entry.database;
        const double handoff = stop ? m_settings.stopEntry->profile.EndSeconds() : m_settings.startDistance->profile.EndSeconds();
        const auto target = stop ? m_settings.stopEntry->profile.EntrySeconds(distance) :
            std::optional<double>{m_settings.startDistance->profile.SecondsAt(m_auto.startDistance)};
        if (!target) return std::nullopt; // a long braking approach may enter this clip's authored range later
        if (*target >= handoff) {
            m_auto.pending = AutoAction::None;
            return std::nullopt;
        }
        for (std::size_t i=0; i<db.Clips().size(); ++i) {
            if (db.Clips()[i].id != named) continue;
            const auto first = entry.clipFirstRow[i];
            if (entry.clipGuids[i] == 0U || first >= entry.clipEndRow[i] ||
                (context.playing && context.playingClip == entry.clipGuids[i])) break;
            const auto row = db.Sample(first);
            if ((row.tags & m_filter.requireAll) != m_filter.requireAll ||
                (m_filter.requireAny && !(row.tags & m_filter.requireAny)) || (row.tags & m_filter.forbid)) break;
            if (i < entry.clipRequirements.size() && !std::ranges::all_of(entry.clipRequirements[i],
                [&](const MovementCondition& cond) {
                    double value = 0;
                    return context.numberParameter && context.numberParameter(cond.parameter,value) &&
                        std::isfinite(value) && value >= cond.min && value <= cond.max;
                })) break;
            const double at = stop ? *target : 0.0;
            m_auto.active = m_auto.pending;
            m_auto.elapsed = 0.0;
            m_auto.pending = AutoAction::None;
            m_clock = {entry.clipGuids[i],m_settings.playbackSpeed,distance,at,stop};
            m_chosenClip = static_cast<std::int32_t>(i);
            m_sinceSwitch = 0;
            PoseSearchDecision decision;
            decision.reason = PoseSearchReason::BetterMatch;
            decision.row = first;
            decision.clipId = named;
            decision.timeSeconds = static_cast<float>(at);
            decision.switched = true;
            decision.message = stop ? "automatic brake distance" : "automatic start distance";
            PublishDecision(std::move(decision),-1,first,false);
            return Playback{m_clock.clip,at,0.F,false,context.playing ? m_settings.blend : 0.F};
        }
        m_auto.pending = AutoAction::None;
        return std::nullopt;
    }

    bool ApplyPivot(const StepInput& context, const LibraryEntry& entry, std::optional<Playback>& command) {
        if (!m_settings.movementPivot) return false;
        if (context.deltaSeconds == 0.0F && m_pivot.active != 0U && context.playingClip == m_pivot.active) return true;
        const auto& setup = *m_settings.movementPivot;
        double grounded = 0.0;
        Math::Vector3 current{}, intent{};
        const bool autoValid = m_auto.valid && m_auto.previous.grounded && !m_auto.previous.blocked;
        if (m_settings.automatic && autoValid) {
            current = Local(m_auto.previous,m_auto.previous.actual);
            intent = Local(m_auto.previous,m_auto.previous.desired);
        }
        const bool valid = m_settings.automatic ? autoValid : (context.numberParameter && context.vectorParameter &&
            context.numberParameter(setup.grounded, grounded) && std::isfinite(grounded) && grounded > .5 &&
            context.vectorParameter(setup.current, current) && context.vectorParameter(setup.intent, intent) &&
            std::isfinite(current.x) && std::isfinite(current.z) && std::isfinite(intent.x) && std::isfinite(intent.z) &&
            std::isfinite(context.deltaSeconds) && context.deltaSeconds > 0.0F && context.deltaSeconds <= .25F);
        const auto angle = valid ? setup.Angle({current.x, current.z}, {intent.x, intent.z}) : std::nullopt;
        if (m_pivot.active != 0U) {
            m_pivot.seconds += valid ? context.deltaSeconds : 0.0;
            const double desiredSpeed = std::hypot(static_cast<double>(intent.x), static_cast<double>(intent.z));
            // Continue through braking even if CURRENT speed reaches zero. Cancel
            // only if the grounded/movement request or clock itself becomes invalid.
            if (valid && desiredSpeed >= setup.minSpeed && context.playingClip == m_pivot.active &&
                std::isfinite(context.playingTimeSeconds) && context.playingTimeSeconds + 1e-6 >= m_pivot.lastTime &&
                context.playingTimeSeconds + 1e-6 < setup.releaseSeconds && m_pivot.seconds < m_pivot.limit) {
                m_pivot.lastTime = context.playingTimeSeconds;
                return true;    // host owns the continuing playback; never seek or restart the fade
            }
            m_pivot.active = 0;
            m_sinceSearch = m_settings.searchInterval;
        }
        if (angle && std::abs(*angle) <= setup.rearmDegrees) m_pivot.armed = true;
        if (!context.playing || !m_pivot.armed || !angle ||
            std::abs(*angle) < setup.enterDegrees || std::abs(*angle) > setup.maxDegrees) return false;

        const auto& database = *entry.database;
        const auto& requested = *angle > 0 ? setup.right : setup.left;
        for (std::size_t i = 0; i < database.Clips().size(); ++i) {
            const auto& clip = database.Clips()[i];
            if (clip.id != requested || clip.looping || clip.mirrored || clip.speed != 1.F || entry.clipGuids[i] == 0U) continue;
            const auto first = entry.clipFirstRow[i], end = entry.clipEndRow[i];
            if (end <= first || setup.releaseSeconds > static_cast<double>(database.Sample(end - 1U).time) + 1e-6) continue;
            const auto row = database.Sample(first);
            if ((row.tags & m_filter.requireAll) != m_filter.requireAll ||
                (m_filter.requireAny != 0U && (row.tags & m_filter.requireAny) == 0U) ||
                (row.tags & m_filter.forbid) != 0U) continue;
            if (i < entry.clipRequirements.size() &&
                !std::ranges::all_of(entry.clipRequirements[i], [&](const MovementCondition& condition) {
                    double value = 0.0;
                    return context.numberParameter && context.numberParameter(condition.parameter, value) && std::isfinite(value) &&
                           value >= condition.min && value <= condition.max;
                })) continue;

            const auto selected = entry.clipGuids[i];
            m_pivot = {selected, false, 0, 0, std::max(.25, 2.0 * setup.releaseSeconds / m_settings.playbackSpeed)};
            m_chosenClip = static_cast<std::int32_t>(i);
            m_sinceSwitch = 0.0F;
            m_routeChanged = false;
            PoseSearchDecision decision;
            decision.reason = PoseSearchReason::MovementPivot;
            decision.row = first;
            decision.clipId = clip.id;
            decision.switched = true;
            decision.message = *angle > 0 ? "grounded right cut" : "grounded left cut";
            decision.route = m_route;
            PublishDecision(std::move(decision), -1, first, false);
            command = Playback{selected, 0.0, m_settings.playbackSpeed, false, m_settings.blend};
            return true;
        }
        return false; // an absent or incompatible pivot asset never blocks ordinary Pose Search
    }

    [[nodiscard]] std::optional<Playback> Choose(const StepInput& context) {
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
                if (auto release = ReleaseProfiledTurn(context,true)) return release;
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
                if (auto release = ReleaseProfiledTurn(context,true)) return release;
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
            if (auto release = ReleaseExplicitTurn(context,true)) return release;
            if (const auto restored=ReleaseProfiledTurn(context,true)) return restored;
            Decide(PoseSearchReason::NoDatabase, "the database \"" + m_databaseName + "\" is not loaded");
            return std::nullopt;
        }
        if (entry != m_entry) {
            if (auto release = ReleaseExplicitTurn(context,true)) return release;
            if (const auto restored = ReleaseProfiledTurn(context,true)) return restored;
            m_pivot.active = 0;
            if (m_settings.databaseMotion) { ClearGroundContext(); m_contextPivotArmed=true; }
            m_entry = entry;
            m_chosenClip = -1;
            m_pendingStart = {};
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
        if (!m_settings.explicitTurnProfiles.empty()) {
            std::optional<Playback> turnCommand;
            if (ApplyExplicitTurn(context, *entry, turnCommand)) return turnCommand;
        }

        const bool interrupted = context.supportsPoseSettle && m_auto.turnContinuous && !m_auto.hasIntent &&
            m_turn.clip != 0U && m_turn.clip == context.playingClip && std::isfinite(context.playingTimeSeconds) &&
            context.playingTimeSeconds + 1e-6 >= m_turn.lastTime && context.playingTimeSeconds < m_turn.release;
        const bool planted = interrupted && m_turn.plant > 0.0 && context.playingTimeSeconds + 1e-6 >= m_turn.plant;
        const auto settle = [&](Playback command) {
            if ((interrupted || m_contextSettle) && !command.rateOnly) {
                command.fadeSeconds = m_settings.turnSettle > 0.F ? m_settings.turnSettle : m_settings.blend;
                command.poseSettle = command.fadeSeconds > 0.F;
                command.plantedSettle = command.poseSettle && planted;
            }
            return command;
        };
        if (m_settings.databaseMotion) {
            std::optional<Playback> movement;
            if (ApplyGroundContext(context,*entry,movement)) {
                if (movement && m_auto.hasIntent) ConsumeDirection();
                return movement ? std::optional<Playback>{settle(*movement)} : std::nullopt;
            }
        }
        if (m_settings.automatic && !m_settings.turnProfiles.empty()) {
            std::optional<Playback> turning;
            if (ApplyProfiledTurn(context,*entry,turning)) {
                // An input release can end the turn while its clock is still held.
                // Take an eligible brake clip now, rather than advancing the discarded
                // turn one more step (and possibly crossing its push-off marker).
                if (turning && turning->rateOnly && m_turn.clip == 0U && m_auto.pending == AutoAction::Stop) {
                    if (const auto brake = BeginAutoDistance(context,*entry)) return settle(*brake);
                } else {
                    m_auto.pending = AutoAction::None;
                }
                return turning;
            }
        }
        if (m_settings.movementPivot) {
            std::optional<Playback> pivotCommand;
            if ((m_settings.automatic ? ApplyPivot(context, *entry, pivotCommand)
                                      : ApplyManualPivot(context, *entry, pivotCommand))) {
                m_auto.pending = AutoAction::None;
                return pivotCommand;
            }
        }

        if (m_settings.automatic) {
            if (const auto command = BeginAutoDistance(context,*entry)) return settle(*command);
        }
        const PoseDatabase& database = *entry->database;
        // A requested GUID appears before the async clip loader produces a
        // pose. Keep the original entry frame and fade through that window.
        // Explicit movement edges above may still supersede this selection.
        if (!context.playing && m_pendingStart.clip && context.playingClip==m_pendingStart.clip &&
            std::isfinite(context.deltaSeconds) && context.deltaSeconds>=0.F) {
            m_pendingStart.wait+=context.deltaSeconds;
            constexpr float kClipLoadGraceSeconds=.35F;
            if (m_pendingStart.wait<kClipLoadGraceSeconds) return std::nullopt;
        }
        m_pendingStart={};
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
        const bool urgentDirection = m_direction.ready && context.playing && playingRow>=0;
        const bool mustSearch = !context.playing || playingRow < 0 || clipEnded || urgentDirection;
        if (urgentDirection) ConsumeDirection();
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
        FillBound(*entry, context, query, notes, {}, urgentDirection);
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
            if ((m_settings.databaseMotion && IsContextClip(*entry,clip)) || IsAutoClip(database.Clips()[clip].id) ||
                (m_settings.movementPivot && m_settings.movementPivot->IsPivot(database.Clips()[clip].id))) return false;
            if (std::ranges::any_of(m_settings.explicitTurnProfiles, [&](const auto& p) {
                    return p.HasClip(database.Clips()[clip].id);
                })) return false;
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
        if (entry->hasRequirements || entry->hasMirrored || traversal.active || m_settings.movementPivot ||
            !m_settings.explicitTurnProfiles.empty() ||
            (m_settings.automatic && (m_settings.startDistance || m_settings.stopEntry || !m_settings.turnProfiles.empty() ||
                                      !m_namedTransitionClips.empty()))) {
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
        } else if ((m_sinceSwitch >= m_settings.minimumSwitch ||
                    (urgentDirection && database.Sample(best->row).clip != static_cast<std::uint32_t>(playingClip))) &&
                   best->distance < currentCost * (1.0F - m_settings.minimumImprovement)) {
            decision.reason = PoseSearchReason::BetterMatch;
            take = true;
        } else {
            decision.reason = PoseSearchReason::KeepCurrent;
            decision.row = playingRow;
        }
        if (take && m_clock.clip != 0U &&
            entry->clipGuids[database.Sample(best->row).clip] == m_clock.clip) {
            decision.row = playingRow;
            decision.reason = PoseSearchReason::KeepCurrent;
            take = false;
        }
        if (!take) {
            PublishDecision(std::move(decision), playingRow, best->row, true, query);
            return std::nullopt;
        }

        const DatabaseSample sample = database.Sample(best->row);
        const DatabaseClip& clip = database.Clips()[sample.clip];

        Playback playback;
        playback.clip = entry->clipGuids[sample.clip];
        const float clipSpeed = clip.speed;
        playback.timeSeconds = static_cast<double>(sample.time) * static_cast<double>(clipSpeed);
        playback.speed = m_settings.playbackSpeed * clipSpeed;
        playback.loop = clip.looping;
        playback.fadeSeconds = (context.playing || (m_settings.databaseMotion && context.playingClip!=0U))
            ? m_settings.blend : 0.0F;
        if (m_settings.databaseMotion && m_auto.valid && m_auto.previous.grounded &&
            playback.clip!=context.playingClip && context.supportsPoseSettle && playback.fadeSeconds>0.F)
            playback.poseSettle=true;
        if (urgentDirection && playback.clip!=context.playingClip) {
            // Start from the displayed pose instead of dragging a second
            // advancing forward gait along for the whole directional fade.
            playback.fadeSeconds=std::min(playback.fadeSeconds,.10F);
            playback.poseSettle=context.supportsPoseSettle && playback.fadeSeconds>0.F;
        }
        if (m_clock.clip != 0U && playback.clip == m_clock.clip) {
            decision.row = playingRow;
            decision.reason = PoseSearchReason::KeepCurrent;
            PublishDecision(std::move(decision), playingRow, best->row, true, query);
            return std::nullopt;
        }

        double decisionTime = sample.time;
        // Do not touch candidate selection, ordinary clips, or existing playback clocks.
        // On entry to the named in-place stop, convert authored physical distance to source
        // clip time. The host then plays forward normally and owns fades, events and contacts.
        if (m_settings.stopEntry && !clip.looping && !clip.mirrored && clip.id == m_settings.stopEntry->clip &&
            (!context.playing || context.playingClip != playback.clip) && context.numberParameter) {
            const auto first = entry->clipFirstRow[sample.clip];
            const auto end = entry->clipEndRow[sample.clip];
            const double lastSample = end > first ? static_cast<double>(database.Sample(end - 1U).time) * clipSpeed : 0.0;
            double remaining = -1.0;
            if (m_settings.stopEntry->profile.EndSeconds() <= lastSample &&
                context.numberParameter(m_settings.stopEntry->parameter, remaining)) {
                if (const auto time = m_settings.stopEntry->profile.EntrySeconds(remaining)) {
                    playback.timeSeconds = *time;
                    decisionTime = *time / clipSpeed;
                }
            }
        }

        decision.row = best->row;
        decision.clipId = clip.id;
        decision.timeSeconds = static_cast<float>(decisionTime);
        decision.switched = true;
        PublishDecision(std::move(decision), playingRow, best->row, true, query);
        m_sinceSwitch = 0.0F;
        m_routeChanged = false;
        m_chosenClip = static_cast<std::int32_t>(sample.clip);
        m_pendingStart={playback.clip,0.F};
        return settle(playback);
    }

private:
    struct ExplicitTurnClock final {
        ClipGuid clip = 0;
        Math::Vector3 approach{}, exit{};
        double elapsed{}, lastTime{}, limit{}, plant{}, release{}, speed{}, progress{};
        bool armed = true;
        bool limitedRate = false;
    };
    ExplicitTurnClock m_explicitTurn{};

    [[nodiscard]] std::optional<Playback> ReleaseExplicitTurn(const StepInput& context,bool reset) {
        std::optional<Playback> result;
        if (m_explicitTurn.limitedRate && context.playing && m_explicitTurn.clip == context.playingClip && context.supportsRateOnly) {
            result = Playback{m_explicitTurn.clip,0.0,m_settings.playbackSpeed,false,0.0F,true};
        }
        if (m_explicitTurn.clip != 0U) m_sinceSearch = m_settings.searchInterval;
        const bool armed = reset || m_explicitTurn.armed;
        m_explicitTurn = {};
        m_explicitTurn.armed = armed;
        return result;
    }

    bool ApplyExplicitTurn(const StepInput& context,const LibraryEntry& entry,std::optional<Playback>& command) {
        if (!m_settings.explicitTurnInputs) return false;
        if (context.deltaSeconds == 0.0F && context.playing && m_explicitTurn.clip != 0U && context.playingClip == m_explicitTurn.clip) return true;
        const auto& setup = *m_settings.explicitTurnInputs;
        double grounded{};
        Math::Vector3 actual{}, desired{};
        const auto dot=[](const Math::Vector3 a,const Math::Vector3 b) {
            return static_cast<double>(a.x)*b.x + static_cast<double>(a.z)*b.z;
        };
        const auto speed=[](const Math::Vector3 v) {
            return std::hypot(static_cast<double>(v.x),static_cast<double>(v.z));
        };
        const bool valid = std::isfinite(context.deltaSeconds) && context.deltaSeconds > 0.F && context.deltaSeconds <= .25F &&
            context.numberParameter && context.vectorParameter && context.numberParameter(setup.grounded,grounded) &&
            std::isfinite(grounded) && grounded > .5 && context.vectorParameter(setup.current,actual) &&
            context.vectorParameter(setup.desired,desired) && std::isfinite(speed(actual)) && std::isfinite(speed(desired));
        const double wanted = speed(desired);
        const bool intent = valid && wanted >= .05;
        if (m_explicitTurn.clip != 0U) {
            m_explicitTurn.elapsed += valid ? context.deltaSeconds : 0.;
            if (!intent || dot(desired,m_explicitTurn.exit) <= 0. || !context.playing || context.playingClip != m_explicitTurn.clip ||
                !std::isfinite(context.playingTimeSeconds) || context.playingTimeSeconds + 1.e-6 < m_explicitTurn.lastTime ||
                context.playingTimeSeconds + 1.e-6 >= m_explicitTurn.release || m_explicitTurn.elapsed >= m_explicitTurn.limit) {
                command = ReleaseExplicitTurn(context,!intent);
                if (command) return true;
                // One frame's decision can end a turn, but never immediately replace it with another turn.
                return false;
            }
            m_explicitTurn.lastTime = context.playingTimeSeconds;
            if (m_explicitTurn.limitedRate && context.supportsRateOnly) {
                if (context.playingTimeSeconds + 1.e-6 < m_explicitTurn.plant) {
                    const auto brake = std::clamp(1.-dot(actual,m_explicitTurn.approach)/m_explicitTurn.speed,0.,1.);
                    m_explicitTurn.progress = std::max(m_explicitTurn.progress,brake);
                    const auto rate = std::clamp((m_explicitTurn.plant*m_explicitTurn.progress-context.playingTimeSeconds)/context.deltaSeconds,
                        0.,setup.maxRate);
                    command = Playback{m_explicitTurn.clip,0.0,static_cast<float>(rate),false,0.F,true};
                } else {
                    command = Playback{m_explicitTurn.clip,0.0,m_settings.playbackSpeed,false,0.F,true};
                    m_explicitTurn.limitedRate = false;
                }
            }
            return true;
        }
        if (!intent) {
            m_explicitTurn.armed = true;
            return false;
        }
        const auto fromSpeed = speed(actual);
        if (fromSpeed < .05) return false;
        const auto signedAngle = ExplicitTurn::TurnSignedAngle(actual.x,actual.z,desired.x,desired.z);
        const auto angle = std::abs(signedAngle);
        if (angle <= setup.rearm) m_explicitTurn.armed = true;
        if (!m_explicitTurn.armed || !context.playing) return false;
        const auto profile = std::ranges::find_if(m_settings.explicitTurnProfiles,[&](const auto& p) { return p.Covers(angle,fromSpeed); });
        if (profile == m_settings.explicitTurnProfiles.end()) return false;
        const bool right = ExplicitTurn::TurnUsesRight(signedAngle,setup.rearSeam,setup.preferRight);
        const auto& requested = right ? profile->right : profile->left;
        const auto index = TransitionClipIndex(context,entry,requested,profile->release,context.playingClip);
        if (!index) return false;
        const auto first = entry.clipFirstRow[*index];
        m_explicitTurn.clip = entry.clipGuids[*index];
        m_explicitTurn.armed = false;
        m_explicitTurn.plant = context.supportsRateOnly ? profile->plant : 0.0;
        m_explicitTurn.release = profile->release;
        m_explicitTurn.limit = std::max(.25, 3.0*profile->release/m_settings.playbackSpeed);
        m_explicitTurn.speed = fromSpeed;
        m_explicitTurn.approach = {static_cast<float>(actual.x/fromSpeed),0.F,static_cast<float>(actual.z/fromSpeed)};
        m_explicitTurn.exit = {static_cast<float>(desired.x/wanted),0.F,static_cast<float>(desired.z/wanted)};
        m_explicitTurn.limitedRate = m_explicitTurn.plant > 0;
        m_chosenClip = static_cast<std::int32_t>(*index);
        m_sinceSwitch = 0;
        m_routeChanged = false;
        PoseSearchDecision decision;
        decision.reason = PoseSearchReason::MovementTurn;
        decision.row = first;
        decision.clipId = requested;
        decision.switched = true;
        decision.message = profile->gait + (right ? " right " : " left ") +
            std::to_string(static_cast<int>(std::lround(angle))) + " degree turn";
        decision.route = m_route;
        PublishDecision(std::move(decision),-1,first,false);
        command = Playback{m_explicitTurn.clip,0.0,m_explicitTurn.limitedRate ? 0.F : m_settings.playbackSpeed,false,m_settings.blend};
        return true;
    }

    [[nodiscard]] std::optional<std::size_t> TransitionClipIndex(const StepInput& context,const LibraryEntry& entry,
        std::string_view requested,double release,ClipGuid exclude=0U) {
        const auto& database = *entry.database;
        bool environmentMeasured = false;
        const auto readNumber = [&](const std::string& name,double& value) {
            if (EnvironmentValue(m_environment,name,value)) {
                if (!environmentMeasured) {
                    std::string notes;
                    MeasureEnvironment(context,notes);
                    environmentMeasured = true;
                }
                return m_environmentKnown && EnvironmentValue(m_environment,name,value);
            }
            return context.numberParameter && context.numberParameter(name,value);
        };
        for (std::size_t i = 0; i < database.Clips().size(); ++i) {
            const auto& clip = database.Clips()[i];
            if (clip.id != requested || clip.looping || clip.mirrored || clip.speed != 1.F || entry.clipGuids[i] == 0U || entry.clipGuids[i] == exclude) continue;
            const auto first = entry.clipFirstRow[i], end = entry.clipEndRow[i];
            if (end <= first || release > static_cast<double>(database.Sample(end - 1U).time) + 1e-6) continue;
            const auto row = database.Sample(first);
            if ((row.tags & m_filter.requireAll) != m_filter.requireAll ||
                (m_filter.requireAny != 0U && (row.tags & m_filter.requireAny) == 0U) ||
                (row.tags & m_filter.forbid) != 0U) continue;
            if (i < entry.clipRequirements.size() &&
                !std::ranges::all_of(entry.clipRequirements[i], [&](const MovementCondition& condition) {
                    double value = 0.0;
                    return readNumber(condition.parameter, value) && std::isfinite(value) &&
                           value >= condition.min && value <= condition.max;
                })) continue;

            return i;
        }
        return std::nullopt;
    }

    bool ApplyManualPivot(const StepInput& context, const LibraryEntry& entry, std::optional<Playback>& command) {
        if (!m_settings.movementPivot) return false;
        if (context.deltaSeconds == 0.0F && context.playing && m_pivot.active != 0U && context.playingClip == m_pivot.active) return true;
        const auto& setup = *m_settings.movementPivot;
        double grounded = 0.0;
        Math::Vector3 current{}, intent{};
        const bool valid = context.numberParameter && context.vectorParameter &&
            context.numberParameter(setup.grounded, grounded) && std::isfinite(grounded) && grounded > .5 &&
            context.vectorParameter(setup.current, current) && context.vectorParameter(setup.intent, intent) &&
            std::isfinite(current.x) && std::isfinite(current.z) && std::isfinite(intent.x) && std::isfinite(intent.z) &&
            std::isfinite(context.deltaSeconds) && context.deltaSeconds > 0.0F && context.deltaSeconds <= .25F;
        const auto angle = valid ? setup.Angle({current.x, current.z}, {intent.x, intent.z}) : std::nullopt;
        if (m_pivot.active != 0U) {
            m_pivot.seconds += valid ? context.deltaSeconds : 0.0;
            const double desiredSpeed = std::hypot(static_cast<double>(intent.x), static_cast<double>(intent.z));
            // Continue through braking even if CURRENT speed reaches zero. Cancel
            // only if the grounded/movement request or clock itself becomes invalid.
            if (valid && context.playing && desiredSpeed >= setup.minSpeed && context.playingClip == m_pivot.active &&
                std::isfinite(context.playingTimeSeconds) && context.playingTimeSeconds + 1e-6 >= m_pivot.lastTime &&
                context.playingTimeSeconds + 1e-6 < setup.releaseSeconds && m_pivot.seconds < m_pivot.limit) {
                m_pivot.lastTime = context.playingTimeSeconds;
                return true;    // host owns the continuing playback; never seek or restart the fade
            }
            m_pivot.active = 0;
            m_sinceSearch = m_settings.searchInterval;
        }
        if (angle && std::abs(*angle) <= setup.rearmDegrees) m_pivot.armed = true;
        if (!context.playing || !m_pivot.armed || !angle ||
            std::abs(*angle) < setup.enterDegrees || std::abs(*angle) > setup.maxDegrees) return false;

        const auto& requested = *angle > 0 ? setup.right : setup.left;
        if (const auto index = TransitionClipIndex(context,entry,requested,setup.releaseSeconds)) {
            const auto i = *index;
            const auto first = entry.clipFirstRow[i];
            const auto& clip = entry.database->Clips()[i];
            const auto selected = entry.clipGuids[i];
            m_pivot = {selected, false, 0, 0, std::max(.25, 2.0 * setup.releaseSeconds / m_settings.playbackSpeed)};
            m_chosenClip = static_cast<std::int32_t>(i);
            m_sinceSwitch = 0.0F;
            m_routeChanged = false;
            PoseSearchDecision decision;
            decision.reason = PoseSearchReason::MovementPivot;
            decision.row = first;
            decision.clipId = clip.id;
            decision.switched = true;
            decision.message = *angle > 0 ? "grounded right cut" : "grounded left cut";
            decision.route = m_route;
            PublishDecision(std::move(decision), -1, first, false);
            command = Playback{selected, 0.0, m_settings.playbackSpeed, false, m_settings.blend};
            return true;
        }
        return false; // an absent or incompatible pivot asset never blocks ordinary Pose Search
    }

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
        m_turnPresetProblem.clear();
        if (!m_settings.turnPreset.empty()) {
            m_turnPresetProblem=ResolveTurnPreset(m_settings,entry);
            if (m_turnPresetProblem.empty()) m_turnPresetProblem=CheckAgainst(m_settings,entry);
            // Named turn clips are transitions, not normal search candidates, even
            // when they belong to another preset. On hot removal keep the old
            // transition exclusion while handing the current cut off to locomotion.
            if (m_turnPresetProblem.empty()) {
                m_namedTransitionClips.clear();
            } else {
                m_settings.turnProfiles.clear();
                std::erase_if(m_namedTransitionClips,[&](const auto& id) {
                    return std::ranges::none_of(entry.database->Clips(),[&](const auto& clip) { return clip.id==id; });
                });
            }
            for (const auto& preset : entry.turnPresets) {
                std::vector<MovementTurnProfile> decoded;
                if (!DecodeTurnPreset(preset,decoded)) continue;
                for (const auto& p : decoded) {
                    m_namedTransitionClips.insert(p.left);
                    m_namedTransitionClips.insert(p.right);
                }
            }
        }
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
                   std::string& notes, const std::optional<Math::Vector3>& requestedExit = {},
                   bool urgentDirection = false) const {
        const PoseDatabase& database = *entry.database;
        FillPredicted(entry, context, query, notes, requestedExit, urgentDirection);
        if (m_settings.automatic && m_auto.valid) {
            const auto velocity = Local(m_auto.previous,requestedExit.value_or(m_auto.previous.actual));
            const std::array<float,3> raw{velocity.x,0.F,velocity.z};
            const auto& channels = database.Schema().channels;
            for (const auto& span : entry.spans) {
                if (span.kind != ChannelKind::RootVelocity) continue;
                const auto channel = std::ranges::find(channels,span.channelId,&FeatureChannel::id);
                // Instantaneous velocity uses the landing exit when requested. Do not overwrite historical
                // or future samples, or an explicitly bound feature.
                if (channel == channels.end() || span.offsetIndex >= channel->offsetsSeconds.size() ||
                    std::abs(channel->offsetsSeconds[span.offsetIndex]) > 1.e-6F ||
                    std::ranges::any_of(m_settings.bindings,[&](const auto& b) { return b.first == span.channelId; }))
                    continue;
                for (std::uint32_t d=0; d<span.dimensions && d<raw.size(); ++d) {
                    const auto i = span.firstDimension+d;
                    const auto dim = database.Dimension(i);
                    query[i] = ((raw[d]-dim.mean)/dim.std)*dim.weight;
                }
            }
        }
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
            if (m_settings.automatic && m_auto.valid && m_settings.predictVelocity.empty()) {
                const auto v = Local(m_auto.previous,m_auto.previous.blocked ? m_auto.previous.actual : m_auto.previous.desired);
                out = {v.x,v.z};
                return true;
            }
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
        if (m_settings.historyPosition.empty() && !m_settings.controllerHistory) {
            return;
        }
        if (!m_history || m_history->WindowSeconds() != m_settings.historySeconds) {
            m_history.emplace(m_settings.historySeconds);
        }
        if (m_settings.controllerHistory) {
            m_historyMissing.clear();
            if (!m_auto.valid) {
                m_historyMissing = "waiting for a Player Controller trajectory sample";
                return;
            }
            const auto& sample=m_auto.previous;
            m_historyClock += sample.seconds;
            m_history->Record(m_historyClock, {sample.position.x,sample.position.z},
                              std::atan2(sample.forward.x,sample.forward.z));
            return;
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
        if (m_settings.historyPosition.empty() && !m_settings.controllerHistory) {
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
    void FillPredicted(const LibraryEntry& entry, const StepInput& context, std::vector<float>& query, std::string& notes,
                       const std::optional<Math::Vector3>& requestedExit = {}, bool urgentDirection = false) const {
        if (m_settings.predictVelocity.empty() && m_settings.pathTarget.empty() &&
            !(m_settings.automatic && m_auto.valid)) {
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
        // Bias the future path toward the newly committed input. The actual
        // root velocity and historical pose features are still untouched.
        input.halflifeSeconds = urgentDirection ? std::min(m_settings.predictHalflife,.06F) : m_settings.predictHalflife;
        if (requestedExit) {
            const auto local=Local(m_auto.previous,*requestedExit);
            input.desiredVelocity={local.x,local.z};
        } else if (!WantedVelocity(context, input.desiredVelocity, notes)) {
            return;
        }
        // Without a current velocity the character is taken to be moving as asked already.
        if (!read(m_settings.predictCurrent, input.currentVelocity)) {
            if (m_settings.automatic && m_auto.valid) {
                const auto v = Local(m_auto.previous,m_auto.previous.actual);
                input.currentVelocity = {v.x,v.z};
            } else input.currentVelocity = input.desiredVelocity;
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
    std::string m_turnPresetProblem;
    std::unordered_set<std::string> m_namedTransitionClips;
    /// The database clip (a copy, possibly time-warped) this node last asked the host to play; -1 before any.
    std::int32_t m_chosenClip = -1;
    struct PendingStart { ClipGuid clip=0U; float wait=0.F; } m_pendingStart;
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
    case PoseSearchReason::MovementPivot:
        return "movement pivot";
    case PoseSearchReason::MovementTurn:
        return "movement turn";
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
            Settings checked=settings;
            if (std::string problem=ResolveTurnPreset(checked,*entry);!problem.empty()) return problem;
            if (std::string problem = CheckAgainst(checked, *entry); !problem.empty()) {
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
