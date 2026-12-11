// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "pose_takedown_asset.h"

#include <algorithm>
#include <exception>
#include <optional>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "ae_file_envelope.h"
#include "logging_macros.h"

namespace AE::Asset {
namespace {

using Json = nlohmann::json;

[[nodiscard]] bool GoodId(const std::string& id) noexcept {
    return !id.empty() && id.size() <= kMaximumPoseTakedownIdBytes && std::ranges::all_of(id, [](const char c) {
               return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
           });
}

} // namespace

bool IsPoseTakedownAssetValid(const PoseTakedownAsset& asset) noexcept {
    if (!GoodId(asset.setId) || asset.json.empty() || asset.json.size() > kMaximumPoseTakedownPayloadBytes) {
        return false;
    }
    try {
        const Json document = Json::parse(asset.json);
        return document.is_object() && document.contains("id") && document.at("id").is_string() &&
               document.at("id").get<std::string>() == asset.setId;
    } catch (const std::exception&) {
        return false;
    }
}

bool SavePoseTakedownAsset(const PoseTakedownAsset& asset, const std::filesystem::path& path) {
    if (!IsPoseTakedownAssetValid(asset)) {
        AE_ERROR("LegacyInteractionAsset: refusing to save an invalid legacy Interaction set to {}", path.string());
        return false;
    }
    const auto* const bytes = reinterpret_cast<const std::byte*>(asset.json.data());
    return WriteAeFile(path, AssetKind::PoseTakedown, std::vector<std::byte>(bytes, bytes + asset.json.size()));
}

bool LoadPoseTakedownAsset(const std::filesystem::path& path, PoseTakedownAsset& outAsset) {
    const std::optional<std::pair<AeFileHeader, std::vector<std::byte>>> file = ReadAeFile(path);
    if (!file.has_value() || file->first.assetType != AssetKind::PoseTakedown || file->second.empty() ||
        file->second.size() > kMaximumPoseTakedownPayloadBytes) {
        AE_ERROR("LegacyInteractionAsset: invalid legacy Interaction envelope {}", path.string());
        return false;
    }
    try {
        PoseTakedownAsset candidate;
        candidate.json.assign(reinterpret_cast<const char*>(file->second.data()), file->second.size());
        const Json document = Json::parse(candidate.json);
        if (!document.is_object() || !document.contains("id") || !document.at("id").is_string()) {
            return false;
        }
        candidate.setId = document.at("id").get<std::string>();
        if (!IsPoseTakedownAssetValid(candidate)) {
            return false;
        }
        outAsset = std::move(candidate);
        return true;
    } catch (const std::exception& exception) {
        AE_ERROR("LegacyInteractionAsset: failed to parse {}: {}", path.string(), exception.what());
        return false;
    }
}

} // namespace AE::Asset
