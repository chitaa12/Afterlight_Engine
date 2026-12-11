// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include "posedrive_takedown_driver.h"
#include "posedrive_takedown_recording.h"

#include <memory>
#include <string>
#include <vector>

namespace AE::PoseDrive {

// Plays a recorded takedown again with no engine: the world is made of the recording's own answers, the driver runs the
// recorded frames, and every call the driver makes must be the next call the recording holds. The first call that is not
// (a different clip, a place that moved, a call that was never made, a call that went missing) is the `divergence`: the
// place where today's code does something else than the run that was recorded. A bug seen in a game becomes a test: record
// it, replay it with the fixed code, and the replay says whether the takedown still goes the way it did.

struct ReplayResult final {
    /// The replay got to the end of the recording with every call matching.
    bool matched = false;
    /// Why it could not start or where it diverged (empty when it matched).
    std::string divergence;
    /// The event of the recording the divergence is at (the recording's size when it was past the end).
    std::size_t eventIndex = 0U;
    /// How the driver stood when the replay ended.
    FlowState state = FlowState::Approaching;
    bool finished = false;
    std::string reason;
    std::size_t frames = 0U;
};

/// Replays `recording` against `set` (the set the recording names, as the game had it). `options` must be the driver's
/// options of the recorded run (the sessions' defaults when none were changed). A truncated recording cannot be replayed.
[[nodiscard]] ReplayResult ReplayTakedown(std::shared_ptr<const TakedownSet> set, const TakedownRecording& recording, const TakedownDriverOptions& options = {});

/// The recording as lines a person can read: what was asked, then each frame's orders, one line each, and how it ended.
/// At most `maximumLines` lines (the rest is summed up in the last).
[[nodiscard]] std::vector<std::string> ExplainTakedown(const TakedownRecording& recording, std::size_t maximumLines = 200U);
/// Same recording, using the canonical Interaction command vocabulary.
[[nodiscard]] std::vector<std::string> ExplainInteraction(const TakedownRecording& recording, std::size_t maximumLines = 200U);

} // namespace AE::PoseDrive
