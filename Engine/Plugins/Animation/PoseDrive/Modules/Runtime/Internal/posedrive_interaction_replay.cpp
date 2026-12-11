// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "posedrive_takedown_replay.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <utility>

namespace AE::PoseDrive {

namespace {

constexpr float kTolerance = 1.0e-3F;

bool Near(const float a, const float b) noexcept {
    return std::abs(a - b) <= kTolerance;
}

bool Near(const double a, const double b) noexcept {
    return std::abs(a - b) <= static_cast<double>(kTolerance);
}

std::string Number(const double value) {
    char buffer[48];
    std::snprintf(buffer, sizeof(buffer), "%.3f", value);
    return buffer;
}

std::string PoseText(const PlanarPose& pose) {
    return "(" + Number(pose.position.x) + ", " + Number(pose.position.y) + ", " + Number(pose.position.z) + ") yaw " + Number(pose.yaw);
}

/// A world that answers from the recording and checks that each call is the next one recorded.
class ReplayWorld final : public CharacterWorld {
public:
    explicit ReplayWorld(const TakedownRecording& recording) : m_recording(recording) {}

    [[nodiscard]] bool Diverged() const noexcept {
        return !m_divergence.empty();
    }
    [[nodiscard]] const std::string& Divergence() const noexcept {
        return m_divergence;
    }
    [[nodiscard]] std::size_t Cursor() const noexcept {
        return m_cursor;
    }
    void Skip() noexcept {
        ++m_cursor;
    }
    [[nodiscard]] const RecordedEvent* Peek() const noexcept {
        return m_cursor < m_recording.events.size() ? &m_recording.events[m_cursor] : nullptr;
    }
    void Fail(std::string message) const {
        if (m_divergence.empty()) {
            m_divergence = std::move(message);
            m_failedAt = m_cursor;
        }
    }
    [[nodiscard]] std::size_t FailedAt() const noexcept {
        return m_failedAt;
    }

    bool PoseOf(const std::string& character, PlanarPose& pose) override {
        const RecordedEvent* e = Expect(RecordedCall::PoseOf, character);
        if (e == nullptr) {
            return false;
        }
        if (e->result) {
            pose = e->pose;
        }
        return e->result;
    }
    bool Place(const std::string& character, const PlanarPose& pose) override {
        const RecordedEvent* e = Expect(RecordedCall::Place, character);
        if (e == nullptr) {
            return false;
        }
        if (!Near(e->pose.position.x, pose.position.x) || !Near(e->pose.position.y, pose.position.y) ||
            !Near(e->pose.position.z, pose.position.z) || !Near(e->pose.yaw, pose.yaw)) {
            Fail("place " + character + ": the recording put it at " + PoseText(e->pose) + ", now it is put at " + PoseText(pose));
            return false;
        }
        return e->result;
    }
    bool PlayClip(const std::string& character, const std::string& clipId, const double time, const float rate, const bool loop,
                  const float fadeSeconds) override {
        const RecordedEvent* e = Expect(RecordedCall::PlayClip, character);
        if (e == nullptr) {
            return false;
        }
        if (e->clip != clipId || !Near(e->time, time) || !Near(e->rate, rate) || e->loop != loop || !Near(e->fade, fadeSeconds)) {
            Fail("play " + character + ": the recording played \"" + e->clip + "\" from " + Number(e->time) + " at " + Number(e->rate) + ", now it plays \"" +
                 clipId + "\" from " + Number(time) + " at " + Number(rate));
            return false;
        }
        return e->result;
    }
    bool ReleaseClip(const std::string& character, const float fadeSeconds) override {
        const RecordedEvent* e = Expect(RecordedCall::ReleaseClip, character);
        if (e == nullptr) {
            return false;
        }
        if (!Near(e->fade, fadeSeconds)) {
            Fail("release " + character + ": the recording faded out over " + Number(e->fade) + ", now over " + Number(fadeSeconds));
            return false;
        }
        return e->result;
    }
    bool ClipTime(const std::string& character, double& seconds) override {
        const RecordedEvent* e = Expect(RecordedCall::ClipTime, character);
        if (e == nullptr) {
            return false;
        }
        if (e->result) {
            seconds = e->time;
        }
        return e->result;
    }
    [[nodiscard]] bool CanRagdoll() const noexcept override {
        const RecordedEvent* e = Expect(RecordedCall::CanRagdoll, {});
        return e != nullptr && e->result;
    }
    bool Ragdoll(const std::string& character, const Math::Vector3& worldImpulse, const float blendSeconds) override {
        const RecordedEvent* e = Expect(RecordedCall::Ragdoll, character);
        if (e == nullptr) {
            return false;
        }
        if (!Near(e->impulse.x, worldImpulse.x) || !Near(e->impulse.y, worldImpulse.y) || !Near(e->impulse.z, worldImpulse.z) || !Near(e->time, static_cast<double>(blendSeconds))) {
            Fail("ragdoll " + character + ": the push or the blend is not the one recorded");
            return false;
        }
        return e->result;
    }

private:
    /// The next recorded event when it is `call` on `character`; otherwise the divergence is noted and none returned.
    const RecordedEvent* Expect(const RecordedCall call, const std::string& character) const {
        if (!m_divergence.empty()) {
            return nullptr;
        }
        if (m_cursor >= m_recording.events.size()) {
            Fail(std::string("the driver made a ") + RecordedCallName(call) + " call after the recording ended");
            return nullptr;
        }
        const RecordedEvent& e = m_recording.events[m_cursor];
        if (e.call != call || e.character != character) {
            Fail(std::string("the driver made a ") + RecordedCallName(call) + " call" + (character.empty() ? "" : " on " + character) + ", the recording has " +
                 RecordedCallName(e.call) + (e.character.empty() ? "" : " on " + e.character));
            return nullptr;
        }
        ++m_cursor;
        return &e;
    }

    const TakedownRecording& m_recording;
    mutable std::size_t m_cursor = 0U;
    mutable std::string m_divergence;
    mutable std::size_t m_failedAt = 0U;
};

} // namespace

ReplayResult ReplayTakedown(std::shared_ptr<const TakedownSet> set, const TakedownRecording& recording, const TakedownDriverOptions& options) {
    ReplayResult result;
    const auto fail = [&](std::string message, const std::size_t at) {
        result.divergence = std::move(message);
        result.eventIndex = at;
        return result;
    };
    if (recording.truncated) {
        return fail("the recording was cut short and cannot be replayed", recording.events.size());
    }
    if (set == nullptr) {
        return fail("there is no takedown set to replay against", 0U);
    }
    std::size_t row = set->rows.size();
    for (std::size_t i = 0U; i < set->rows.size(); ++i) {
        if (set->rows[i].id == recording.row) {
            row = i;
        }
    }
    if (row == set->rows.size()) {
        return fail("the set \"" + set->id + "\" has no row \"" + recording.row + "\" any more", 0U);
    }
    auto world = std::make_shared<ReplayWorld>(recording);
    const ClipDurationFn durations = [&recording](const std::string& clip, double& seconds) {
        const auto found = recording.durations.find(clip);
        if (found == recording.durations.end() || !found->second.known) {
            return false;
        }
        seconds = found->second.seconds;
        return true;
    };
    double now = recording.startClock;
    TakedownDriver::Started started = TakedownDriver::Start(set, row, recording.attacker, recording.victim, durations, world, now, options);
    if (!started.problem.empty()) {
        return fail("it does not start: " + started.problem, world->Cursor());
    }
    if (world->Diverged()) {
        return fail(world->Divergence(), world->FailedAt());
    }
    DriverReport last;
    while (world->Peek() != nullptr) {
        const RecordedEvent& event = *world->Peek();
        if (event.call == RecordedCall::Interrupt) {
            world->Skip();
            started.driver->Interrupt(event.clip);
            continue;
        }
        if (event.call != RecordedCall::Tick) {
            return fail(std::string("the recording has a ") + RecordedCallName(event.call) + " call the driver did not make", world->Cursor());
        }
        world->Skip();
        now += event.time;
        last = started.driver->Update(now);
        ++result.frames;
        if (world->Diverged()) {
            return fail(world->Divergence(), world->FailedAt());
        }
    }
    result.matched = true;
    result.state = started.driver->State();
    result.finished = started.driver->Finished();
    result.reason = last.reason;
    result.eventIndex = recording.events.size();
    return result;
}

namespace {

std::vector<std::string> ExplainRecording(const TakedownRecording& recording, const std::size_t maximumLines, const bool legacy) {
    std::vector<std::string> lines;
    lines.push_back(std::string(legacy ? "takedown" : "interaction variant") + " \"" + recording.row + "\" of set \"" +
                    recording.set + (legacy ? "\": attacker " : "\": initiator ") + recording.attacker +
                    (legacy ? ", victim " : ", recipient ") + recording.victim +
                    ", started at clock " + Number(recording.startClock) + " s");
    if (recording.truncated) {
        lines.push_back("the recording was cut short after " + std::to_string(recording.events.size()) + " calls");
    }
    double clock = recording.startClock;
    std::size_t frame = 0U;
    std::size_t omitted = 0U;
    const std::size_t room = maximumLines > 2U ? maximumLines - 2U : 0U;
    for (const RecordedEvent& e : recording.events) {
        std::string line;
        switch (e.call) {
            case RecordedCall::Tick:
                clock += e.time;
                ++frame;
                continue;
            case RecordedCall::PoseOf:
            case RecordedCall::CanRagdoll:
            case RecordedCall::ClipTime:
                continue; // questions, not orders: the orders say what happened
            case RecordedCall::Place:
                line = "place " + e.character + " at " + PoseText(e.pose);
                break;
            case RecordedCall::PlayClip:
                line = "play \"" + e.clip + "\" on " + e.character + " from " + Number(e.time) + " s at x" + Number(e.rate) + ", fade " + Number(e.fade);
                break;
            case RecordedCall::ReleaseClip:
                line = "release " + e.character + ", fade " + Number(e.fade);
                break;
            case RecordedCall::Ragdoll:
                line = "ragdoll " + e.character + " with a push of (" + Number(e.impulse.x) + ", " + Number(e.impulse.y) + ", " + Number(e.impulse.z) + ")";
                break;
            case RecordedCall::Interrupt:
                line = "the game interrupted: " + e.clip;
                break;
        }
        if (!e.result && e.call != RecordedCall::Interrupt) {
            line += " (the world refused)";
        }
        if (lines.size() < room) {
            lines.push_back("frame " + std::to_string(frame) + " (" + Number(clock) + " s): " + line);
        } else {
            ++omitted;
        }
    }
    if (omitted > 0U) {
        lines.push_back("... and " + std::to_string(omitted) + " more orders");
    }
    lines.push_back(std::to_string(frame) + " frames, " + std::to_string(recording.events.size()) + " calls");
    return lines;
}

} // namespace

std::vector<std::string> ExplainTakedown(const TakedownRecording& recording, const std::size_t maximumLines) {
    return ExplainRecording(recording, maximumLines, true);
}

std::vector<std::string> ExplainInteraction(const TakedownRecording& recording, const std::size_t maximumLines) {
    return ExplainRecording(recording, maximumLines, false);
}

} // namespace AE::PoseDrive
