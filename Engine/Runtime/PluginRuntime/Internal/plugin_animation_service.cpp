// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "plugin_runtime_internal.h"

#include "animation_clip_asset.h"
#include "animation_sequencer.h"
#include "model_animations.h"
#include "plugin_host_context.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <system_error>
#include <unordered_map>
#include <unordered_set>

namespace AE::PluginRuntime {

namespace {

struct ClipEntry final {
    std::shared_ptr<const Asset::AnimationClipAsset> clip;
    /// The skeleton's bones by name -> the track that moves them (index into clip->bones), -1 for none.
    std::vector<std::int32_t> trackOf;
};

/// One plugin's clips.
struct PluginClips final {
    std::unordered_map<AeClip, std::shared_ptr<const ClipEntry>> clips;
};

std::mutex g_mutex;
std::unordered_map<Plugins::PluginHostContext*, std::shared_ptr<PluginClips>> g_plugins;
AeClip g_nextClip = 1U;

Plugins::PluginHostContext* AnimationContext(const AeHost* host) {
    Plugins::PluginHostContext* const context = Plugins::PluginHostContext::From(host);
    if (context == nullptr || context->IsShuttingDown() || !context->HasCapability(AE_CAPABILITY_RUNTIME_ANIMATION)) {
        return nullptr;
    }
    return context;
}

std::shared_ptr<PluginClips> PluginOf(const AeHost* host) {
    auto* const context = AnimationContext(host);
    if (context == nullptr) {
        return nullptr;
    }
    std::scoped_lock lock(g_mutex);
    if (const auto found = g_plugins.find(context); found != g_plugins.end()) {
        return found->second;
    }
    auto plugin = std::make_shared<PluginClips>();
    g_plugins.emplace(context, plugin);
    context->OnUnload([context] {
        std::scoped_lock inner(g_mutex);
        g_plugins.erase(context);
    });
    return plugin;
}

std::shared_ptr<const ClipEntry> Find(const std::shared_ptr<PluginClips>& plugin, const AeClip clip) {
    std::scoped_lock lock(g_mutex);
    const auto it = plugin->clips.find(clip);
    return it == plugin->clips.end() ? nullptr : it->second;
}

AeClip LoadClip(const AeHost* host, const char* path) {
    const auto plugin = PluginOf(host);
    if (!plugin || path == nullptr || *path == '\0') {
        return 0U;
    }
    auto clip = std::make_shared<Asset::AnimationClipAsset>();
    if (!Asset::LoadAnimationClipAsset(std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(path))), *clip)) {
        return 0U;
    }
    auto entry = std::make_shared<ClipEntry>();
    std::unordered_map<std::string_view, std::int32_t> trackByName;
    for (std::size_t i = 0U; i < clip->bones.size(); ++i) {
        if (!clip->bones[i].samples.empty()) {
            trackByName.emplace(clip->bones[i].bone, static_cast<std::int32_t>(i));
        }
    }
    entry->trackOf.assign(clip->rest.size(), -1);
    for (std::size_t i = 0U; i < clip->rest.size(); ++i) {
        if (const auto found = trackByName.find(clip->rest[i].bone); found != trackByName.end()) {
            entry->trackOf[i] = found->second;
        }
    }
    entry->clip = std::move(clip);
    std::scoped_lock lock(g_mutex);
    const AeClip handle = g_nextClip++;
    plugin->clips.emplace(handle, std::move(entry));
    return handle;
}

void ReleaseClip(const AeHost* host, const AeClip clip) {
    if (const auto plugin = PluginOf(host)) {
        std::scoped_lock lock(g_mutex);
        plugin->clips.erase(clip);
    }
}

AeResult ClipInfo(const AeHost* host, const AeClip clip, AeClipInfo* info) {
    const auto plugin = PluginOf(host);
    if (!plugin) {
        return AE_ERR_DENIED;
    }
    if (info == nullptr || info->structSize < sizeof(AeClipInfo)) {
        return AE_ERR_INVALID_ARGUMENT;
    }
    const auto entry = Find(plugin, clip);
    if (!entry) {
        return AE_ERR_NOT_FOUND;
    }
    info->durationSeconds = entry->clip->durationSeconds;
    info->boneCount = static_cast<std::uint32_t>(entry->clip->rest.size());
    info->skeletal = entry->clip->IsSkeletal() ? 1 : 0;
    info->conformed = entry->clip->conformed ? 1 : 0;
    return AE_OK;
}

std::uint32_t ClipId(const AeHost* host, const AeClip clip, char* buffer, const std::uint32_t capacity) {
    const auto plugin = PluginOf(host);
    const auto entry = plugin ? Find(plugin, clip) : nullptr;
    if (!entry) {
        return 0U;
    }
    const std::string& id = entry->clip->clipId;
    const std::uint32_t needed = static_cast<std::uint32_t>(id.size() + 1U);
    if (buffer != nullptr && capacity > 0U) {
        const std::uint32_t count = std::min<std::uint32_t>(capacity - 1U, static_cast<std::uint32_t>(id.size()));
        std::memcpy(buffer, id.data(), count);
        buffer[count] = '\0';
    }
    return needed;
}

AeResult RestBone(const AeHost* host, const AeClip clip, const std::uint32_t index, AeRestBone* bone) {
    const auto plugin = PluginOf(host);
    if (!plugin) {
        return AE_ERR_DENIED;
    }
    if (bone == nullptr || bone->structSize < sizeof(AeRestBone)) {
        return AE_ERR_INVALID_ARGUMENT;
    }
    const auto entry = Find(plugin, clip);
    if (!entry) {
        return AE_ERR_NOT_FOUND;
    }
    if (index >= entry->clip->rest.size()) {
        return AE_ERR_INVALID_ARGUMENT;
    }
    const Asset::AnimationAssetRestBone& rest = entry->clip->rest[index];
    // The name lives in the clip, which the plugin's handle keeps alive.
    bone->name = rest.bone.c_str();
    bone->parent = rest.parent;
    bone->position[0] = rest.position.x;
    bone->position[1] = rest.position.y;
    bone->position[2] = rest.position.z;
    bone->rotation[0] = rest.rotation.x;
    bone->rotation[1] = rest.rotation.y;
    bone->rotation[2] = rest.rotation.z;
    bone->rotation[3] = rest.rotation.w;
    bone->scale[0] = rest.scale.x;
    bone->scale[1] = rest.scale.y;
    bone->scale[2] = rest.scale.z;
    return AE_OK;
}

AeResult SampleLocal(const AeHost* host, const AeClip clip, const double timeSeconds, const std::int32_t looping,
                     AeBoneTransform* out, const std::uint32_t count) {
    const auto plugin = PluginOf(host);
    if (!plugin) {
        return AE_ERR_DENIED;
    }
    const auto entry = Find(plugin, clip);
    if (!entry) {
        return AE_ERR_NOT_FOUND;
    }
    const Asset::AnimationClipAsset& asset = *entry->clip;
    if (out == nullptr || count != asset.rest.size()) {
        return AE_ERR_INVALID_ARGUMENT;
    }
    double time = std::isfinite(timeSeconds) ? timeSeconds : 0.0;
    if (asset.durationSeconds > 0.0) {
        time = looping != 0 ? std::fmod(std::fmod(time, asset.durationSeconds) + asset.durationSeconds, asset.durationSeconds)
                            : std::clamp(time, 0.0, asset.durationSeconds);
    }
    for (std::size_t i = 0U; i < asset.rest.size(); ++i) {
        const Asset::AnimationAssetRestBone& rest = asset.rest[i];
        Math::Vector3 position = rest.position;
        Math::Quaternion rotation = rest.rotation;
        Math::Vector3 scale = rest.scale;
        if (entry->trackOf[i] >= 0) {
            const Core::TransformPose pose =
                Scene::SampleAnimationTrack(asset.bones[static_cast<std::size_t>(entry->trackOf[i])].samples, time);
            position = pose.position;
            rotation = pose.rotation;
            scale = pose.scale;
        }
        AeBoneTransform& transform = out[i];
        transform.position[0] = position.x;
        transform.position[1] = position.y;
        transform.position[2] = position.z;
        transform.rotation[0] = rotation.x;
        transform.rotation[1] = rotation.y;
        transform.rotation[2] = rotation.z;
        transform.rotation[3] = rotation.w;
        transform.scale[0] = scale.x;
        transform.scale[1] = scale.y;
        transform.scale[2] = scale.z;
    }
    return AE_OK;
}

std::uint32_t EventCount(const AeHost* host, const AeClip clip) {
    const auto plugin = PluginOf(host);
    if (!plugin) {
        return 0U;
    }
    const auto entry = Find(plugin, clip);
    return entry ? static_cast<std::uint32_t>(entry->clip->events.size()) : 0U;
}

AeResult ClipEvent(const AeHost* host, const AeClip clip, const std::uint32_t index, AeClipEvent* event) {
    const auto plugin = PluginOf(host);
    if (!plugin) {
        return AE_ERR_DENIED;
    }
    if (event == nullptr || event->structSize < sizeof(AeClipEvent)) {
        return AE_ERR_INVALID_ARGUMENT;
    }
    const auto entry = Find(plugin, clip);
    if (!entry) {
        return AE_ERR_NOT_FOUND;
    }
    if (index >= entry->clip->events.size()) {
        return AE_ERR_INVALID_ARGUMENT;
    }
    const Asset::AnimationAssetEvent& source = entry->clip->events[index];
    event->timeSeconds = source.timeSeconds;
    // The id lives in the clip, which the plugin's handle keeps alive.
    event->id = source.eventId.c_str();
    return AE_OK;
}

AeResult InspectClipFile(const AeHost* host, const char* path, AeClipFileSummary* out) {
    if (AnimationContext(host) == nullptr) {
        return AE_ERR_DENIED;
    }
    if (path == nullptr || *path == '\0' || out == nullptr || out->structSize < sizeof(AeClipFileSummary)) {
        return AE_ERR_INVALID_ARGUMENT;
    }
    const std::filesystem::path native(std::u8string(reinterpret_cast<const char8_t*>(path)));
    std::filesystem::path model;
    std::string take;
    const bool embedded = Asset::SplitEmbeddedClipPath(native, model, take);
    std::error_code error;
    if (!std::filesystem::is_regular_file(embedded ? model : native, error)) {
        return AE_ERR_NOT_FOUND;
    }
    const Asset::AnimationClipSummary summary = Asset::InspectAnimationClipFileSummary(native);
    if (!summary.valid) {
        return AE_ERR_FAILED;
    }
    out->durationSeconds = summary.durationSeconds;
    out->conformed = summary.conformed ? 1 : 0;
    out->hasRest = summary.hasRest ? 1 : 0;
    out->hasBoneTracks = summary.hasBones ? 1 : 0;
    out->objectSampleCount = static_cast<std::uint32_t>(summary.objectSampleCount);
    out->eventCount = static_cast<std::uint32_t>(summary.eventCount);
    out->boneTrackCount = static_cast<std::uint32_t>(summary.boneTrackCount);
    out->objectTrackCount = static_cast<std::uint32_t>(summary.objectTrackCount);
    out->restBoneCount = static_cast<std::uint32_t>(summary.restBoneCount);
    out->morphTrackCount = static_cast<std::uint32_t>(summary.morphTrackCount);
    return AE_OK;
}

const AeAnimationService kTable{
    {static_cast<std::uint32_t>(sizeof(AeAnimationService)), 3U},
    &LoadClip,
    &ReleaseClip,
    &ClipInfo,
    &ClipId,
    &RestBone,
    &SampleLocal,
    &EventCount,
    &ClipEvent,
    &InspectClipFile,
};

} // namespace

const AeAnimationService* AnimationServiceTable() noexcept {
    return &kTable;
}

} // namespace AE::PluginRuntime
