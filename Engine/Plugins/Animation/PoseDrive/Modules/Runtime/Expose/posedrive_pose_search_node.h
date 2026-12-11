// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include "posedrive_library.h"
#include "posedrive_router.h"
#include "posedrive_search.h"
#include "posedrive_environment_profile.h"
#include "posedrive_traversal_library.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include "posedrive_environment.h"

#include <string>
#include <string_view>
#include <vector>

namespace AE::PoseDrive {

// The Pose Search graph node. It is a node of the type "posedrive.pose_search" in the plugin SDK's graph service
// (ae_graph.h): each step it decides which clip of a pose database the character should be playing and
// where in it, and the engine plays that clip, fades between switches, and mixes root motion and events as it does
// for any clip. The node holds no pose of its own.
//
// What the node does is set by its parameters, never by code:
//   database             Text   name of a database in the `PoseDatabaseLibrary` (this or `router`, not both)
//   router               Text   name of a Pose Router (posedrive_router.h): its rows read the graph's number parameters and
//                               say which database to search; a changed route must hold `router.hold` seconds (default 0.15)
//                               before the node follows it
//   bind.<channelId>     Text   the graph's Vector3 parameter that supplies that schema channel's values; for a channel
//                               with several offsets the parameters are `<name>.0`, `<name>.1`, ... (one per offset).
//                               Position and velocity channels read (x, y, z); trajectory channels read (x, z).
//                               A channel without a binding keeps the values of the pose being played (the
//                               "continuing pose"), so it never pulls a switch.
//   predict.velocity     Text   the graph's Vector3 parameter with the velocity the player asks for (x and z, metres per
//                               second, in the character's frame). With it, every trajectory channel without a binding is
//                               filled from the path the character will take (see posedrive_trajectory.h), so a character
//                               asked to run forward looks for the poses that lead to running forward.
//   probe.position      Text   the Vector3 parameter with where the character stands (world, its feet); with it the node
//   probe.heading       Text   measures its surroundings with rays (the host's physics) and a category can read them as
//                              numbers: param.env.groundHeight, env.slope, env.wallDistance, env.obstacleHeight,
//                              env.headClearance, env.dropAhead (see posedrive_environment.h). probe.heading is the number
//                              parameter with the yaw in radians (0 along +Z, positive toward +X; default 0). The rays
//                              also hit the character's own collider unless probe.layerMask leaves its layer out.
//   probe.layerMask      Float  which collision layers the rays hit (default all)
//   probe.stepUp, probe.groundRange, probe.waistHeight, probe.wallRange, probe.maxObstacleHeight, probe.ceilingRange,
//   probe.ledgeDistance, probe.ledgeRange   Float  the probe's distances in metres (defaults in ProbeSettings)
//   shape.faceRange, shape.maxHeight, shape.maxDepth, shape.gapRange, shape.maxWidth, shape.step, shape.topTolerance,
//   shape.landingRange, shape.levelTolerance, shape.clearanceRange, shape.gapDepthRange, shape.gapMinimumDrop,
//   shape.stepUp   Float  the shape probes' distances in metres (defaults in ShapeSettings); shape.faceHeights   Text  the
//                  heights of the forward rays, comma separated. A graph node can take all of them, and the probe's
//                  above, from an Environment Profile (`environment.profile`, see posedrive_environment_profile.h).
//   history.position     Text   the Vector3 parameter with where the character is (world x, z). With it the node records the
//   history.heading             path it really took (history.heading: the number parameter with the yaw in radians, 0 along
//   history.seconds             +Z, positive toward +X; default 0) and fills the PAST offsets (below zero) of every trajectory
//                              and root-velocity channel without a binding from it, instead of a straight-line guess; an
//                              offset the record does not reach yet keeps the prediction. history.seconds (Float, default 2,
//                              at most 10) is how long the record is kept; see posedrive_pose_history.h.
//   path.target          Text   instead of predict.velocity: the Vector3 parameter with a place to go (world x, z). The wanted
//   path.position        Text   velocity is then the one that takes the character from the Vector3 parameter with where it is
//                               (world x, z) to the target, in its own frame, at path.speed (default 1.5 m/s), slowing inside
//                               path.arrivalRadius (0.5 m) and stopping inside path.stopRadius (0.05 m). Both are needed.
//   path.heading         Text   the number parameter with the character's yaw in radians (0 along +Z, positive toward +X);
//                               without it the character is taken to face +Z. Movement categories and the predicted
//                               trajectory then follow the path too.
//   predict.current      Text   the parameter with the velocity now (without it the character is taken to move as asked)
//   predict.facing       Text   the parameter with the way to face (without it: toward the velocity)
//   predict.halflife     Float  seconds for the velocity and facing to cover half the way to what is asked (default 0.3)
//   category.<id>        Text   a category of what the character is doing, as data: "speed=0.2..1.6; direction=-45..45;
//                               param.sliding=1; param.height=0.5..2; tags=walk,jog". speed (m/s) and direction (degrees from
//                               where the character faces, a range like 150..-150 goes through 180) read the wanted velocity;
//                               param.<name> reads a number of the graph (one number or min..max); at least one is needed; tags
//                               are the schema tags that serve the category. It can be locomotion, a jump phase, a traversal, an
//                               interaction, a transition: the node only selects poses by tag. With any category each search
//                               is limited to the poses of the most specific category that fits (the one in use is kept while
//                               the state is within the margins). Do not combine with requireAnyTags.
//   movement.velocity    Text   the Vector3 parameter with the wanted velocity (x, z); without it predict.velocity
//   movement.speedMargin Float  m/s a velocity may leave the current category before it changes (default 0.1)
//   movement.directionMargin Float  the same in degrees (default 10)
//   movement.parameterMargin Float  the same for param ranges (default 0)
//   searchInterval       Float  seconds between searches while a clip plays (default 0.1)
//   minimumImprovement   Float  how much better (0..1, a fraction of the continuing pose's cost) a candidate must be
//                               to switch (default 0.1)
//   minimumSwitch        Float  seconds the node plays a clip before it may switch again (default 0.2)
//   neighborhood         Float  seconds either side of the playing time within the same clip that count as "already
//                               there", so the best candidate is not the pose being played (default 0.2)
//   candidates           Float  how many nearest rows are asked for (1..64, default 4)
//   blend                Float  seconds to fade on a switch (default 0.2)
//   playbackSpeed        Float  playback rate of the chosen clip (default 1)
//   requireTags / requireAnyTags / forbidTags   Text   comma separated schema tag names: hard filters applied before
//                               any ranking
//   cache                Bool   reuse recent answers (default true); cacheCapacity and cacheMaxAgeFrames (Float) size it
//
// Every choice carries a reason (`PoseSearchReason`) and the costs that decided it, read through `Explain()` or the
// instance's `LastDecision()`.

inline constexpr std::string_view kPoseSearchNodeType = "posedrive.pose_search";

/// Why the node did what it did on its last search.
enum class PoseSearchReason : std::uint8_t {
    /// It has not searched yet.
    None = 0,
    /// Nothing was playing: took the best match.
    Initial,
    /// The playing clip ran out of rows: took the best match.
    ClipEnded,
    /// A candidate beat the playing pose by the required margin.
    BetterMatch,
    /// The playing pose no longer passes the tag filter (for example its movement category changed): took the best
    /// match at once, without the improvement margin.
    FilterExcludesPlaying,
    /// Nothing beat the playing pose by enough, or it switched too recently.
    KeepCurrent,
    /// The playing pose was the best there was (every candidate was in its neighborhood).
    AlreadyBest,
    /// The filter let no row through.
    NoCandidate,
    /// The named database is not in the library.
    NoDatabase,
    /// The node follows a router and no row of it holds for the graph's inputs now.
    NoRoute,
    /// The router chose another database, and the playing clip is not one of its clips: took its best match.
    RouteChanged,
    /// The node's settings cannot be used with the database (see the message).
    InvalidSettings,
};

[[nodiscard]] std::string_view PoseSearchReasonName(PoseSearchReason reason) noexcept;

struct PoseSearchDecision final {
    PoseSearchReason reason = PoseSearchReason::None;
    /// The row the node switched to, or the row it is staying on (-1 when none).
    std::int64_t row = -1;
    std::string clipId;
    float timeSeconds = 0.0F;
    /// Squared distance of the best candidate and of the playing pose to the query (negative: not known).
    float candidateCost = -1.0F;
    float currentCost = -1.0F;
    std::uint32_t candidatesConsidered = 0U;
    std::uint32_t rowsEvaluated = 0U;
    bool fromCache = false;
    bool switched = false;
    /// With a router: the router and row that decided, as "router/row".
    std::string route;
    std::string message;
};

inline constexpr std::size_t kPoseSearchTraceCapacity = 256U;

/// A row in the active database for this decision. A negative row means no row was selected or comparable.
struct PoseSearchTraceRow final {
    std::int64_t row = -1;
    ClipGuid clip = 0U;
    std::string clipId;
    float timeSeconds = 0.0F;
    bool operator==(const PoseSearchTraceRow&) const = default;
};

/// Squared normalized/weighted contributions, in schema order. Missing rows use -1, not zero.
struct PoseSearchTraceChannelCost final {
    std::string channelId;
    float continuing = -1.0F;
    float candidate = -1.0F;
    bool operator==(const PoseSearchTraceChannelCost&) const = default;
};

/// Schema-space ground position (metres) and optional facing decoded from the exact scored features.
struct PoseSearchTracePathPoint final {
    float seconds = 0.0F;
    std::array<float, 2> position{};
    std::optional<std::array<float, 2>> facing;
    bool operator==(const PoseSearchTracePathPoint&) const = default;
};

/// One actual runtime decision. A router's pending match need not be the database that was searched.
struct PoseSearchTraceFrame final {
    std::uint64_t inputFrame = 0U;
    PoseSearchReason reason = PoseSearchReason::None;
    std::string message;
    std::string matchedRoute;
    std::string requestedDatabase;
    std::string activeRoute;
    std::string activeDatabase;
    ClipGuid playingClip = 0U;
    double playingTimeSeconds = 0.0;
    PoseSearchTraceRow continuing;
    PoseSearchTraceRow candidate;
    PoseSearchTraceRow selected;
    float continuingCost = -1.0F;
    float candidateCost = -1.0F;
    std::uint32_t candidatesConsidered = 0U;
    std::uint32_t rowsEvaluated = 0U;
    bool searched = false;
    bool fromCache = false;
    bool switched = false;
    std::vector<PoseSearchTraceChannelCost> channelCosts;
    std::vector<PoseSearchTracePathPoint> queryPath;
    std::vector<PoseSearchTracePathPoint> continuingPath;
    std::vector<PoseSearchTracePathPoint> selectedPath;
    bool operator==(const PoseSearchTraceFrame&) const = default;
};

struct PoseSearchTraceSnapshot final {
    std::vector<PoseSearchTraceFrame> frames;   // oldest to newest
    std::uint64_t dropped = 0U;
    bool operator==(const PoseSearchTraceSnapshot&) const = default;
};

/// One setting of a node: what the graph author typed.
enum class SettingKind : std::uint8_t { Float, Bool, Text };

struct NodeSetting final {
    std::string name;
    SettingKind kind = SettingKind::Float;
    /// Float and Bool (0 or 1).
    float value = 0.0F;
    /// Text.
    std::string text;
};

/// What the graph tells the node each step.
struct StepInput final {
    float deltaSeconds = 0.0F;
    /// What the node is playing now: a clip's asset guid and where in it.
    bool playing = false;
    ClipGuid playingClip = 0U;
    double playingTimeSeconds = 0.0;
    /// The graph's Vector3 parameter of that name, or false when it has none.
    std::function<bool(const std::string& name, Math::Vector3& out)> vectorParameter;
    /// Casts a ray into the world (unit direction, layer mask), for the node's probes; empty when the host has no
    /// physics. False when it hits nothing.
    std::function<bool(const Math::Vector3& origin, const Math::Vector3& direction, float maxDistance,
                       std::uint32_t layerMask, ProbeHit& hit)>
        raycast;
    /// The graph's number parameter of that name (a switch is 0 or 1), or false when it has none.
    std::function<bool(const std::string& name, double& out)> numberParameter;
};

/// What the node asks the graph to play.
struct Playback final {
    ClipGuid clip = 0U;
    double timeSeconds = 0.0;
    float speed = 1.0F;
    bool loop = false;
    float fadeSeconds = 0.0F;
};

/// One node of the type. It decides, the graph plays.
class PoseSearchNode {
public:
    virtual ~PoseSearchNode() = default;
    [[nodiscard]] virtual std::unique_ptr<PoseSearchNode> Clone() const = 0;
    /// A change to play, or none to carry on.
    [[nodiscard]] virtual std::optional<Playback> Step(const StepInput& input) = 0;
    [[nodiscard]] virtual std::string Explain() const = 0;
    [[nodiscard]] virtual const PoseSearchDecision& LastDecision() const noexcept = 0;
    /// Opt-in, per-instance capture; call on the same thread as Step. Disabling releases its history.
    /// Clones start unarmed and the snapshot is an independent copy.
    virtual void SetTraceCapture(bool enabled) = 0;
    [[nodiscard]] virtual PoseSearchTraceSnapshot TraceSnapshot() const = 0;
    /// Borrowed on the Step thread only; invalidated by the next Step or capture change.
    [[nodiscard]] virtual const PoseSearchTraceFrame* LastTraceFrame() const noexcept = 0;
    [[nodiscard]] virtual std::uint64_t Searches() const noexcept = 0;
    [[nodiscard]] virtual std::uint64_t CacheHits() const noexcept = 0;
    /// The movement category the last search used (empty when the node has none or none fit).
    [[nodiscard]] virtual std::string MovementCategoryId() const = 0;
    /// The database the node is searching now (empty before its first step).
    [[nodiscard]] virtual std::string DatabaseName() const = 0;
};

/// The node settings that say what `profile` says: every probe.* and shape.* distance. A node that takes a profile starts
/// from these, and any setting of its own after them wins.
[[nodiscard]] std::vector<NodeSetting> NodeSettingsOfProfile(const EnvironmentProfile& profile);

/// Why `settings` cannot be used (empty: they can). Names that need the database are checked once it is in `library`.
[[nodiscard]] std::string ValidatePoseSearchSettings(const std::vector<NodeSetting>& settings, const PoseDatabaseLibrary& library,
                                                     const SearchSettings& defaults, const RouterLibrary* routers = nullptr,
                                                     const TraversalLibrary* traversals = nullptr);
/// A node for `settings`, or null when they cannot be used.
[[nodiscard]] std::unique_ptr<PoseSearchNode> CreatePoseSearchNode(const std::vector<NodeSetting>& settings,
                                                                   std::shared_ptr<PoseDatabaseLibrary> library,
                                                                   const SearchSettings& defaults,
                                                                   std::shared_ptr<RouterLibrary> routers = nullptr,
                                                                   std::shared_ptr<TraversalLibrary> traversals = nullptr);

} // namespace AE::PoseDrive
