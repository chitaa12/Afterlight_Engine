// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include "ae_file_envelope.h"
#include "animation_clip_asset.h"
#include "posedrive_asset_clip_support.h"
#include "posedrive_document.h"

#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace AE::PoseDrive {

/// The document's view of the project: `.ae*` files read and written through the engine's envelope, a guid's file from a
/// table, and clips made from the engine's clip assets.
inline DocumentIo MakeIo(const std::map<std::uint64_t, std::filesystem::path>& files) {
    DocumentIo io;
    io.read = [](const std::string& path, const std::uint32_t kind) -> std::optional<std::string> {
        const auto file = Asset::ReadAeFile(PathFromUtf8(path));
        if (!file.has_value() || static_cast<std::uint32_t>(file->first.assetType) != kind) {
            return std::nullopt;
        }
        return std::string(reinterpret_cast<const char*>(file->second.data()), file->second.size());
    };
    io.write = [](const std::string& path, const std::uint32_t kind, const std::string& payload) {
        const auto* bytes = reinterpret_cast<const std::byte*>(payload.data());
        return Asset::WriteAeFile(PathFromUtf8(path), static_cast<Asset::AssetKind>(kind), std::vector<std::byte>(bytes, bytes + payload.size()));
    };
    io.resolve = [&files](const AssetId guid) {
        const auto found = files.find(guid);
        return found == files.end() ? std::string{} : PathToUtf8(found->second);
    };
    io.loadClip = [](const std::string& path) -> std::shared_ptr<const PoseClip> {
        auto clip = std::make_shared<Asset::AnimationClipAsset>();
        if (!Asset::LoadAnimationClipAsset(PathFromUtf8(path), *clip)) {
            return nullptr;
        }
        return MakeAssetClip(std::move(clip));
    };
    io.inspectClip = [](const std::string& path, ClipFileSummary& out) {
        const Asset::AnimationClipSummary summary = Asset::InspectAnimationClipFileSummary(PathFromUtf8(path));
        out.valid = summary.valid;
        out.conformed = summary.conformed;
        out.hasRest = summary.hasRest;
        out.hasBones = summary.hasBones;
        out.durationSeconds = summary.durationSeconds;
        out.objectSampleCount = summary.objectSampleCount;
        out.eventCount = summary.eventCount;
        out.boneTrackCount = summary.boneTrackCount;
        out.objectTrackCount = summary.objectTrackCount;
        out.restBoneCount = summary.restBoneCount;
        out.morphTrackCount = summary.morphTrackCount;
        return true;
    };
    return io;
}


} // namespace AE::PoseDrive
