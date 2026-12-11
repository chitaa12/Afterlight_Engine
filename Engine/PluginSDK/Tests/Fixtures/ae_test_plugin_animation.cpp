// Copyright (c) 2026 Westward Studio. All Rights Reserved.

// Fixture for the runtime's plugin services tests: an ABI 3 plugin that reads a clip through "ae.animation.v1". The
// test says which file in "ae.report.v1"'s `argument`. Plain C ABI only.

#include "ae_animation.h"

#include <cstdio>

namespace {

struct ReportService {
    AeServiceHeader header;
    void (*note)(const char* what);
    const char* (*argument)();
};

const ReportService* g_report = nullptr;

void Note(const char* what) {
    if (g_report != nullptr && g_report->note != nullptr) {
        g_report->note(what);
    }
}

const char* const kCapabilities[] = {"ae.runtime.animation"};

int32_t Initialize(const AeHost* host) {
    g_report = static_cast<const ReportService*>(host->getService(host, "ae.report.v1"));
    const auto* animation = static_cast<const AeAnimationService*>(host->getService(host, AE_SERVICE_ANIMATION));
    if (animation == nullptr || g_report == nullptr || g_report->argument == nullptr) {
        return 1;
    }
    if (animation->header.version >= 3U && animation->header.structSize >= sizeof(AeAnimationService) &&
        animation->inspectClipFile != nullptr) {
        AeClipFileSummary summary{};
        summary.structSize = sizeof(summary);
        char line[160];
        const AeResult inspected = animation->inspectClipFile(host, g_report->argument(), &summary);
        if (inspected == AE_OK) {
            std::snprintf(line, sizeof(line), "summary duration=%g rest=%u tracks=%u events=%u",
                          summary.durationSeconds, static_cast<unsigned>(summary.restBoneCount),
                          static_cast<unsigned>(summary.boneTrackCount), static_cast<unsigned>(summary.eventCount));
            Note(line);
        }
        const AeResult missing = animation->inspectClipFile(host, "/no/such/clip.acast", &summary);
        Note(missing == AE_ERR_NOT_FOUND && summary.eventCount == 2U ? "missing summary: unchanged" : "missing summary: unexpected");
        summary.structSize = 1U;
        Note(animation->inspectClipFile(host, g_report->argument(), &summary) == AE_ERR_INVALID_ARGUMENT
                 ? "short summary: refused" : "short summary: accepted");
    }
    Note(animation->loadClip(host, "/no/such/clip.acast") == 0U ? "missing file: refused" : "missing file: loaded");
    const AeClip clip = animation->loadClip(host, g_report->argument());
    if (clip == 0U) {
        return 2;
    }
    AeClipInfo info{};
    info.structSize = sizeof(info);
    animation->clipInfo(host, clip, &info);
    char line[160];
    std::snprintf(line, sizeof(line), "info duration=%g bones=%u skeletal=%d", info.durationSeconds,
                  static_cast<unsigned>(info.boneCount), static_cast<int>(info.skeletal));
    Note(line);
    char id[32] = {};
    animation->clipId(host, clip, id, sizeof(id));
    std::snprintf(line, sizeof(line), "id %s", id);
    Note(line);
    for (uint32_t i = 0U; i < info.boneCount; ++i) {
        AeRestBone bone{};
        bone.structSize = sizeof(bone);
        animation->restBone(host, clip, i, &bone);
        std::snprintf(line, sizeof(line), "bone %u %s parent=%d y=%g", static_cast<unsigned>(i), bone.name,
                      static_cast<int>(bone.parent), static_cast<double>(bone.position[1]));
        Note(line);
    }
    if (animation->header.version >= 2U) {
        std::snprintf(line, sizeof(line), "events %u", static_cast<unsigned>(animation->eventCount(host, clip)));
        Note(line);
        AeClipEvent event{};
        event.structSize = sizeof(event);
        if (animation->clipEvent(host, clip, 1U, &event) == AE_OK) {
            std::snprintf(line, sizeof(line), "event 1 %s t=%g", event.id, event.timeSeconds);
            Note(line);
        }
        Note(animation->clipEvent(host, clip, 2U, &event) == AE_ERR_INVALID_ARGUMENT ? "event 2: refused" : "event 2: accepted");
    }
    AeBoneTransform pose[2] = {};
    animation->sampleLocal(host, clip, 0.5, 0, pose, 2U);
    std::snprintf(line, sizeof(line), "half: hand y=%g", static_cast<double>(pose[1].position[1]));
    Note(line);
    animation->sampleLocal(host, clip, 3.5, 1, pose, 2U); // wraps to 0.5
    std::snprintf(line, sizeof(line), "wrapped: hand y=%g", static_cast<double>(pose[1].position[1]));
    Note(line);
    animation->sampleLocal(host, clip, 9.0, 0, pose, 2U); // clamps to the end
    std::snprintf(line, sizeof(line), "clamped: hand y=%g", static_cast<double>(pose[1].position[1]));
    Note(line);
    Note(animation->sampleLocal(host, clip, 0.0, 0, pose, 3U) == AE_ERR_INVALID_ARGUMENT ? "wrong count: refused" : "wrong count: accepted");
    animation->releaseClip(host, clip);
    Note(animation->clipInfo(host, clip, &info) == AE_ERR_NOT_FOUND ? "released: gone" : "released: still there");
    return 0;
}

void Shutdown(const AeHost*) {}

const AePluginDescriptor kDescriptor{
    AE_PLUGIN_ABI_VERSION,
    static_cast<uint32_t>(sizeof(AePluginDescriptor)),
    "ae.test-animation",
    "Animation Fixture Plugin",
    1U,
    0U,
    0U,
    0U,
    AE_ENGINE_PROTOCOL_VERSION,
    kCapabilities,
    1U,
    &Initialize,
    &Shutdown,
};

} // namespace

extern "C" AE_PLUGIN_EXPORT const AePluginDescriptor* AeNativePluginEntry() {
    return &kDescriptor;
}
