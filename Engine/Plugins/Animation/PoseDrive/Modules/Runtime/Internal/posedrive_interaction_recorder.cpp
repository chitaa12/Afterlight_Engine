// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "posedrive_takedown_recorder.h"

#include <utility>

namespace AE::PoseDrive {

RecordingWorld::RecordingWorld(std::shared_ptr<CharacterWorld> inner, std::shared_ptr<TakedownRecording> recording)
    : m_inner(std::move(inner)), m_recording(std::move(recording)) {}

void RecordingWorld::Note(TakedownRecording& recording, RecordedEvent event) {
    if (recording.events.size() >= TakedownRecording::kMaximumEvents) {
        recording.truncated = true;
        return;
    }
    recording.events.push_back(std::move(event));
}

bool RecordingWorld::PoseOf(const std::string& character, PlanarPose& pose) {
    const bool result = m_inner->PoseOf(character, pose);
    RecordedEvent event;
    event.call = RecordedCall::PoseOf;
    event.character = character;
    event.result = result;
    if (result) {
        event.pose = pose;
    }
    Note(*m_recording, std::move(event));
    return result;
}

bool RecordingWorld::Place(const std::string& character, const PlanarPose& pose) {
    const bool result = m_inner->Place(character, pose);
    RecordedEvent event;
    event.call = RecordedCall::Place;
    event.character = character;
    event.pose = pose;
    event.result = result;
    Note(*m_recording, std::move(event));
    return result;
}

bool RecordingWorld::PlayClip(const std::string& character, const std::string& clipId, const double time, const float rate, const bool loop,
                              const float fadeSeconds) {
    const bool result = m_inner->PlayClip(character, clipId, time, rate, loop, fadeSeconds);
    RecordedEvent event;
    event.call = RecordedCall::PlayClip;
    event.character = character;
    event.clip = clipId;
    event.time = time;
    event.rate = rate;
    event.loop = loop;
    event.fade = fadeSeconds;
    event.result = result;
    Note(*m_recording, std::move(event));
    return result;
}

bool RecordingWorld::ReleaseClip(const std::string& character, const float fadeSeconds) {
    const bool result = m_inner->ReleaseClip(character, fadeSeconds);
    RecordedEvent event;
    event.call = RecordedCall::ReleaseClip;
    event.character = character;
    event.fade = fadeSeconds;
    event.result = result;
    Note(*m_recording, std::move(event));
    return result;
}

bool RecordingWorld::ClipTime(const std::string& character, double& seconds) {
    const bool result = m_inner->ClipTime(character, seconds);
    RecordedEvent event;
    event.call = RecordedCall::ClipTime;
    event.character = character;
    event.result = result;
    event.time = result ? seconds : 0.0;
    Note(*m_recording, std::move(event));
    return result;
}

bool RecordingWorld::CanRagdoll() const noexcept {
    const bool result = m_inner->CanRagdoll();
    try {
        RecordedEvent event;
        event.call = RecordedCall::CanRagdoll;
        event.result = result;
        Note(*m_recording, std::move(event));
    } catch (...) {
        m_recording->truncated = true;
    }
    return result;
}

bool RecordingWorld::Ragdoll(const std::string& character, const Math::Vector3& worldImpulse, const float blendSeconds) {
    const bool result = m_inner->Ragdoll(character, worldImpulse, blendSeconds);
    RecordedEvent event;
    event.call = RecordedCall::Ragdoll;
    event.character = character;
    event.impulse = worldImpulse;
    event.time = blendSeconds;
    event.result = result;
    Note(*m_recording, std::move(event));
    return result;
}

ClipDurationFn RecordClipDurations(ClipDurationFn inner, std::shared_ptr<TakedownRecording> recording) {
    return [inner = std::move(inner), recording = std::move(recording)](const std::string& clipId, double& seconds) {
        const bool known = inner ? inner(clipId, seconds) : false;
        if (recording->durations.size() < 256U || recording->durations.contains(clipId)) {
            recording->durations[clipId] = RecordedDuration{known ? seconds : 0.0, known};
        }
        return known;
    };
}

} // namespace AE::PoseDrive
