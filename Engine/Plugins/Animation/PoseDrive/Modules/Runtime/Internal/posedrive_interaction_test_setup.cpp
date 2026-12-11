// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "posedrive_interaction_test_setup.h"

#include <cmath>
#include <cstdint>
#include <fstream>
#include <limits>
#include <system_error>
#include <utility>

#include <nlohmann/json.hpp>

namespace AE::PoseDrive {
namespace {

using Json = nlohmann::json;
constexpr std::uintmax_t kMaximumSetupBytes = 256U * 1024U;

[[nodiscard]] bool IsValid(const InteractionTestSetup& setup) {
    if (!std::isfinite(setup.leader.position.x) || !std::isfinite(setup.leader.position.z) ||
        setup.leader.position.y != 0.0F || !std::isfinite(setup.leader.yaw) || !std::isfinite(setup.distance) ||
        setup.distance < 0.0F || setup.distance > InteractionTestSetup::kMaximumDistance ||
        !std::isfinite(setup.bearing) || std::abs(setup.bearing) > InteractionTestSetup::kMaximumAngle ||
        !std::isfinite(setup.facing) || std::abs(setup.facing) > InteractionTestSetup::kMaximumAngle) {
        return false;
    }
    for (const auto& [name, value] : setup.graphNumbers) {
        if (name.empty() || !std::isfinite(value)) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool ReadFloat(const Json& object, const char* name, float& out) {
    const auto value = object.find(name);
    if (value == object.end() || !value->is_number()) {
        return false;
    }
    const double number = value->get<double>();
    if (!std::isfinite(number) || std::abs(number) > std::numeric_limits<float>::max()) {
        return false;
    }
    out = static_cast<float>(number);
    return true;
}

} // namespace

PlanarPose InteractionTestSetup::PartnerPose() const noexcept {
    const float angle = bearing + leader.yaw;
    return {Math::Vector3{leader.position.x + distance * std::sin(angle), leader.position.y,
                          leader.position.z + distance * std::cos(angle)}, facing};
}

std::filesystem::path InteractionTestSetupPath(const std::filesystem::path& contentRoot, const std::uint64_t assetGuid) {
    if (assetGuid == 0U || !contentRoot.is_absolute()) {
        return {};
    }
    // A ContentRoot reported with a trailing slash still names the same directory.
    auto root = contentRoot.lexically_normal();
    if (!root.has_filename()) {
        root = root.parent_path();
    }
    if (root == root.root_path() || root.parent_path().empty()) {
        return {};
    }
    return root.parent_path() / "Saved" / "PoseDrive" / "InteractionTests" / (std::to_string(assetGuid) + ".json");
}

std::optional<InteractionTestSetup> LoadInteractionTestSetup(const std::filesystem::path& settingsPath) {
    if (settingsPath.empty()) {
        return std::nullopt;
    }
    std::ifstream input(settingsPath, std::ios::binary | std::ios::ate);
    if (!input) {
        return std::nullopt;
    }
    const auto size = input.tellg();
    if (size <= 0 || size > static_cast<std::streamoff>(kMaximumSetupBytes)) {
        return std::nullopt;
    }
    std::string bytes(static_cast<std::size_t>(size), '\0');
    input.seekg(0);
    if (!input.read(bytes.data(), static_cast<std::streamsize>(bytes.size()))) {
        return std::nullopt;
    }
    const Json root = Json::parse(bytes, nullptr, false);
    if (!root.is_object() || !root.contains("version") || root["version"] != 1 ||
        !root.contains("leader") || !root["leader"].is_object() || !root.contains("partner") ||
        !root["partner"].is_object() || !root.contains("graphNumbers") || !root["graphNumbers"].is_object()) {
        return std::nullopt;
    }
    InteractionTestSetup setup;
    const Json& leader = root["leader"];
    const Json& partner = root["partner"];
    if (!ReadFloat(leader, "x", setup.leader.position.x) || !ReadFloat(leader, "z", setup.leader.position.z) ||
        !ReadFloat(leader, "yaw", setup.leader.yaw) || !ReadFloat(partner, "distance", setup.distance) ||
        !ReadFloat(partner, "bearing", setup.bearing) || !ReadFloat(partner, "facing", setup.facing)) {
        return std::nullopt;
    }
    for (const auto& [name, value] : root["graphNumbers"].items()) {
        if (!value.is_number()) {
            return std::nullopt;
        }
        setup.graphNumbers.emplace(name, value.get<double>());
    }
    return IsValid(setup) ? std::optional<InteractionTestSetup>{std::move(setup)} : std::nullopt;
}

bool SaveInteractionTestSetup(const std::filesystem::path& path, const InteractionTestSetup& setup) {
    if (!IsValid(setup) || path.empty()) {
        return false;
    }
    const Json root{{"version", 1},
                    {"leader", {{"x", setup.leader.position.x}, {"z", setup.leader.position.z}, {"yaw", setup.leader.yaw}}},
                    {"partner", {{"distance", setup.distance}, {"bearing", setup.bearing}, {"facing", setup.facing}}},
                    {"graphNumbers", setup.graphNumbers}};
    std::string bytes;
    try {
        bytes = root.dump(2);
    } catch (const Json::type_error&) {
        return false;
    }
    if (bytes.size() > kMaximumSetupBytes) {
        return false;
    }
    std::filesystem::path staging;
    std::error_code error;
    std::filesystem::create_directories(path.parent_path(), error);
    if (error) {
        return false;
    }
    // A force-quit can leave a staging folder. Try another slot instead of blocking every future Save.
    for (int slot = 0; slot < 16; ++slot) {
        auto candidate = path;
        candidate += ".saving-" + std::to_string(slot);
        if (std::filesystem::create_directory(candidate, error)) {
            staging = std::move(candidate);
            break;
        }
        if (error && error != std::errc::file_exists) {
            return false;
        }
    }
    if (staging.empty()) {
        return false;
    }
    const auto file = staging / "test.json";
    struct Cleanup final {
        const std::filesystem::path& file;
        const std::filesystem::path& directory;
        ~Cleanup() {
            std::error_code ignored;
            std::filesystem::remove(file, ignored);
            std::filesystem::remove(directory, ignored);
        }
    } cleanup{file, staging};
    {
        std::ofstream output(file, std::ios::binary | std::ios::trunc);
        output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        output.close();
        if (!output) {
            return false;
        }
    }
    std::filesystem::rename(file, path, error);
    return !error;
}

} // namespace AE::PoseDrive
