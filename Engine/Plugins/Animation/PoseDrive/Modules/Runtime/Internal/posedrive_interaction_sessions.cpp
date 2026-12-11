// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "posedrive_takedown_sessions.h"

#include "posedrive_takedown_recorder.h"
#include "posedrive_takedown_search.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <utility>

namespace AE::PoseDrive {

const char* FlowStateName(const FlowState state) noexcept {
    switch (state) {
        case FlowState::Approaching:
            return "approaching";
        case FlowState::Playing:
            return "playing";
        case FlowState::Finished:
            return "finished";
        case FlowState::Interrupted:
            return "interrupted";
        case FlowState::Aborted:
            return "aborted";
    }
    return "unknown";
}

TakedownSessions::TakedownSessions(SessionDependencies dependencies) : m_deps(std::move(dependencies)) {}

bool TakedownSessions::InUse(const std::string& character) const {
    return std::ranges::any_of(m_running, [&](const auto& entry) { return entry.second.info.attacker == character || entry.second.info.victim == character; });
}

void TakedownSessions::Keep(SessionInfo info) {
    const std::uint64_t id = info.id;
    m_kept[id] = std::move(info);
    while (m_kept.size() > kMaximumKept) {
        m_recordings.erase(m_kept.begin()->first);
        m_kept.erase(m_kept.begin());
    }
}

SessionStart TakedownSessions::Start(const StartRequest& request) {
    SessionStart result;
    if (!m_deps.world || !m_deps.findSet || !m_deps.clipDuration) {
        result.problem = "interactions are not set up here";
        return result;
    }
    if (request.attacker.empty() || request.victim.empty() || request.attacker == request.victim) {
        result.problem = "an interaction needs two different characters";
        return result;
    }
    if (m_running.size() >= kMaximumActive) {
        result.problem = "too many interactions are running";
        return result;
    }
    if (InUse(request.attacker) || InUse(request.victim)) {
        result.problem = "a character is already in an interaction";
        return result;
    }
    const std::shared_ptr<const TakedownSet> set = m_deps.findSet(request.set);
    if (set == nullptr) {
        result.problem = "the interaction set \"" + request.set + "\" is not in the project";
        return result;
    }
    PlanarPose attackerPose;
    PlanarPose victimPose;
    if (!m_deps.world->PoseOf(request.attacker, attackerPose)) {
        result.problem = "the attacker \"" + request.attacker + "\" is not a character in the world";
        return result;
    }
    if (!m_deps.world->PoseOf(request.victim, victimPose)) {
        result.problem = "the victim \"" + request.victim + "\" is not a character in the world";
        return result;
    }
    std::size_t row = 0U;
    if (request.row.empty()) {
        const std::shared_ptr<const TakedownSet> sets[] = {set};
        const TakedownSearch found = SearchTakedown(sets, attackerPose, victimPose, [](const std::string&, double&) { return false; });
        if (!found.problem.empty()) {
            result.problem = found.problem;
            return result;
        }
        if (found.candidates.empty()) {
            result.problem = "no row of \"" + request.set + "\" fits where the two characters stand";
            return result;
        }
        row = found.candidates.front().row;
    } else {
        const TakedownRow* named = FindRow(*set, request.row);
        if (named == nullptr) {
            result.problem = "the interaction set \"" + request.set + "\" has no row \"" + request.row + "\"";
            return result;
        }
        row = static_cast<std::size_t>(named - set->rows.data());
    }
    std::shared_ptr<TakedownRecording> recording;
    std::shared_ptr<CharacterWorld> world = m_deps.world;
    ClipDurationFn durations = m_deps.clipDuration;
    if (m_deps.record) {
        recording = std::make_shared<TakedownRecording>();
        recording->set = set->id;
        recording->row = set->rows[row].id;
        recording->attacker = request.attacker;
        recording->victim = request.victim;
        recording->startClock = m_now;
        world = std::make_shared<RecordingWorld>(world, recording);
        durations = RecordClipDurations(durations, recording);
    }
    TakedownDriver::Started started = TakedownDriver::Start(set, row, request.attacker, request.victim, durations, world, m_now, m_deps.driver);
    if (!started.problem.empty()) {
        result.problem = std::move(started.problem);
        return result;
    }
    Running running;
    running.driver = std::move(started.driver);
    running.recording = recording;
    running.info.id = m_next++;
    running.info.set = set->id;
    running.info.row = set->rows[row].id;
    running.info.attacker = request.attacker;
    running.info.victim = request.victim;
    result.id = running.info.id;
    result.row = running.info.row;
    m_running.emplace(result.id, std::move(running));
    return result;
}

bool TakedownSessions::Interrupt(const std::uint64_t id, const std::string& reason) {
    const auto found = m_running.find(id);
    if (found == m_running.end()) {
        return false;
    }
    const std::string why = reason.empty() ? "interrupted by the game" : reason;
    if (found->second.recording) {
        RecordedEvent event;
        event.call = RecordedCall::Interrupt;
        event.clip = why;
        RecordingWorld::Note(*found->second.recording, std::move(event));
    }
    found->second.driver->Interrupt(why);
    return true;
}

std::optional<SessionInfo> TakedownSessions::Info(const std::uint64_t id) const {
    if (const auto running = m_running.find(id); running != m_running.end()) {
        return running->second.info;
    }
    if (const auto kept = m_kept.find(id); kept != m_kept.end()) {
        return kept->second;
    }
    return std::nullopt;
}

std::shared_ptr<const TakedownRecording> TakedownSessions::Recording(const std::uint64_t id) const {
    if (const auto running = m_running.find(id); running != m_running.end()) {
        return running->second.recording;
    }
    const auto kept = m_recordings.find(id);
    return kept == m_recordings.end() ? nullptr : kept->second;
}

std::vector<std::string> TakedownSessions::TakeNotices() {
    return std::exchange(m_notices, {});
}

void TakedownSessions::Update(const double deltaSeconds) {
    if (!std::isfinite(deltaSeconds) || deltaSeconds < 0.0) {
        return;
    }
    m_now += deltaSeconds;
    for (auto it = m_running.begin(); it != m_running.end();) {
        Running& running = it->second;
        if (running.recording) {
            RecordedEvent tick;
            tick.call = RecordedCall::Tick;
            tick.time = deltaSeconds;
            RecordingWorld::Note(*running.recording, std::move(tick));
        }
        const DriverReport report = running.driver->Update(m_now);
        running.info.state = report.state;
        running.info.reason = report.reason;
        for (const std::string& what : report.refused) {
            m_notices.push_back("interaction " + std::to_string(running.info.id) + ": " + what);
        }
        for (const std::string& who : report.ragdollUnavailable) {
            running.info.ragdollUnavailable.push_back(who);
            m_notices.push_back("interaction " + std::to_string(running.info.id) + ": the world cannot ragdoll " + who + "; it was released instead");
        }
        if (report.finished) {
            running.info.finished = true;
            if (running.recording) {
                m_recordings[running.info.id] = std::move(running.recording);
            }
            Keep(std::move(running.info));
            it = m_running.erase(it);
        } else {
            ++it;
        }
    }
}

} // namespace AE::PoseDrive
