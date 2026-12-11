// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "extension_installer.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <fstream>
#include <iterator>
#include <system_error>
#include <utility>

#include <nlohmann/json.hpp>

#include "asset_guid.h"
#include "tar_gz_archive.h"

namespace AE::Online {
namespace {

using Json = nlohmann::json;
constexpr std::uint64_t kMaximumExtensionManifestBytes = 64U * 1024U;

[[nodiscard]] bool IsSafeHttpsUrl(const std::string& value) {
    if (value.size() < 9U || value.size() > 2048U || !value.starts_with("https://") ||
        value.find_first_of("\r\n\t \\") != std::string::npos) return false;
    const std::size_t end = value.find_first_of("/:?#", 8U);
    const std::string_view host(value.data() + 8U,
        (end == std::string::npos ? value.size() : end) - 8U);
    return !host.empty() && host.find('@') == std::string_view::npos;
}


[[nodiscard]] bool IsSafePluginId(const std::string& value) {
    return !value.empty() && value.size() <= 64U &&
        std::all_of(value.begin(), value.end(), [](const unsigned char c) {
            return std::islower(c) != 0 || std::isdigit(c) != 0 || c == '.' || c == '-' || c == '_';
        });
}

[[nodiscard]] bool IsPlainFileName(const std::string& value) {
    return !value.empty() && value.size() <= 128U && value != "." && value != ".." &&
        value.find('/') == std::string::npos && value.find('\\') == std::string::npos;
}

[[nodiscard]] bool IsVersionText(const std::string& value) {
    if (value.empty() || value.size() > 32U) return false;
    std::size_t parts = 0U;
    std::size_t start = 0U;
    while (start < value.size()) {
        const std::size_t end = value.find('.', start);
        const std::string_view part(value.data() + start,
            (end == std::string::npos ? value.size() : end) - start);
        if (part.empty() || part.size() > 5U ||
            !std::all_of(part.begin(), part.end(), [](const unsigned char c) { return std::isdigit(c) != 0; }))
            return false;
        ++parts;
        if (parts > 3U) return false;
        if (end == std::string::npos) break;
        start = end + 1U;
    }
    return parts == 3U;
}

[[nodiscard]] std::string PlatformManifestKey(const std::string_view packagePlatform) {
    return packagePlatform.starts_with("android-") ? "android" : std::string(packagePlatform);
}

[[nodiscard]] bool HasOnlyRootManifest(const std::filesystem::path& root,
                                       std::filesystem::path& manifestPath,
                                       std::string& errorMessage) {
    std::error_code error;
    for (std::filesystem::recursive_directory_iterator it(
             root, std::filesystem::directory_options::skip_permission_denied, error), end;
         !error && it != end; it.increment(error)) {
        if (it->is_symlink(error)) {
            errorMessage = "Extension archives may not contain symbolic links.";
            return false;
        }
        if (it->is_regular_file(error)) {
            const std::string extension = it->path().extension().string();
            const bool descriptor = extension == ".plugin";
            if (!descriptor) continue;
            if (it->path().parent_path() != root || !manifestPath.empty()) {
                errorMessage = "The package must contain exactly one root-level plugin descriptor.";
                return false;
            }
            manifestPath = it->path();
        }
    }
    if (error) {
        errorMessage = "Unable to inspect the extracted extension: " + error.message();
        return false;
    }
    if (manifestPath.empty()) {
        errorMessage = "The package has no root-level .plugin descriptor.";
        return false;
    }
    return true;
}

[[nodiscard]] bool IsAndroidElfForTarget(const std::filesystem::path& library,
                                                const std::string_view packagePlatform) {
    if (!packagePlatform.starts_with("android-")) return true;
    std::ifstream input(library, std::ios::binary);
    std::array<unsigned char, 20U> header{};
    input.read(reinterpret_cast<char*>(header.data()), static_cast<std::streamsize>(header.size()));
    if (input.gcount() != static_cast<std::streamsize>(header.size()) ||
        header[0] != 0x7fU || header[1] != 'E' || header[2] != 'L' || header[3] != 'F' ||
        header[4] != 2U || header[5] != 1U) return false;
    const std::uint16_t machine = static_cast<std::uint16_t>(header[18]) |
                                  (static_cast<std::uint16_t>(header[19]) << 8U);
    if (packagePlatform == "android-arm64-v8a") return machine == 183U;
    if (packagePlatform == "android-x86_64") return machine == 62U;
    return false;
}

[[nodiscard]] bool IsSupportedPackagePlatform(const std::string_view platform) {
    return platform == "android-arm64-v8a" || platform == "android-x86_64" ||
           platform == "windows" || platform == "linux";
}

[[nodiscard]] bool ValidateManifest(const std::filesystem::path& root,
                                    const std::filesystem::path& manifestPath,
                                    const ExtensionListing& listing,
                                    const ExtensionPackage& package,
                                    std::string& errorMessage) {
    std::error_code error;
    const std::uintmax_t manifestBytes = std::filesystem::file_size(manifestPath, error);
    if (error || manifestBytes == 0U || manifestBytes > kMaximumExtensionManifestBytes) {
        errorMessage = "The extension descriptor is empty or exceeds 64 KiB.";
        return false;
    }
    Json manifest;
    try {
        std::ifstream input(manifestPath, std::ios::binary);
        manifest = Json::parse(input);
    } catch (const std::exception&) {
        errorMessage = "The extension descriptor is not valid JSON.";
        return false;
    }
    if (!manifest.is_object() || !manifest.contains("id") || !manifest["id"].is_string() ||
        !manifest.contains("version") || !manifest["version"].is_string()) {
        errorMessage = "The extension descriptor must contain string id and version fields.";
        return false;
    }
    const std::string id = manifest["id"].get<std::string>();
    const std::string version = manifest["version"].get<std::string>();
    if (!IsSafePluginId(id) || id != listing.id) {
        errorMessage = "The package extension ID does not match the catalog listing.";
        return false;
    }
    if (!IsVersionText(version) || version != listing.version) {
        errorMessage = "The package extension version does not match the catalog listing.";
        return false;
    }

    const std::string platformKey = PlatformManifestKey(package.platform);
    if (manifest.contains("platforms")) {
        if (!manifest["platforms"].is_array()) {
            errorMessage = "The descriptor platforms field must be an array.";
            return false;
        }
        bool supported = false;
        for (const Json& entry : manifest["platforms"]) {
            if (entry.is_string() && entry.get<std::string>() == platformKey) supported = true;
        }
        if (!supported) {
            errorMessage = "The extension descriptor does not declare support for " + platformKey + ".";
            return false;
        }
    }
    if (!manifest.contains("libraries") || !manifest["libraries"].is_object() ||
        !manifest["libraries"].contains(platformKey) || !manifest["libraries"][platformKey].is_string()) {
        errorMessage = "The extension has no native library declared for " + platformKey + ".";
        return false;
    }
    const std::string libraryName = manifest["libraries"][platformKey].get<std::string>();
    if (!IsPlainFileName(libraryName)) {
        errorMessage = "The extension library must be a plain file name inside its package folder.";
        return false;
    }
    const std::filesystem::path libraryPath = root / libraryName;
    const auto status = std::filesystem::symlink_status(libraryPath, error);
    if (error || std::filesystem::is_symlink(status) || !std::filesystem::is_regular_file(status)) {
        errorMessage = "The declared native library is missing or is not a regular file.";
        return false;
    }
    if (!IsAndroidElfForTarget(libraryPath, package.platform)) {
        errorMessage = "The Android native library ELF class, byte order, or CPU ABI does not match the package target.";
        return false;
    }
    return true;
}

[[nodiscard]] bool RemoveTree(const std::filesystem::path& path) {
    std::error_code error;
    std::filesystem::remove_all(path, error);
    return !error;
}

} // namespace

ExtensionInstallOutcome InstallExtensionPackage(const std::filesystem::path& archive,
                                                 const ExtensionListing& listing,
                                                 const ExtensionPackage& package,
                                                 const std::filesystem::path& extensionsRoot) {
    if (!IsSafePluginId(listing.id) || listing.version.empty() || !IsSupportedPackagePlatform(package.platform) ||
        package.bytes == 0U || package.bytes > kMaximumExtensionCatalogPackageBytes ||
        !ParseSha256Hex(package.sha256).has_value()) {
        return {false, false, "The catalog listing contains invalid package metadata.", {}};
    }
    const auto packageMatch = std::find_if(listing.packages.begin(), listing.packages.end(),
        [&](const ExtensionPackage& candidate) {
            return candidate.platform == package.platform && candidate.url == package.url &&
                   candidate.sha256 == package.sha256 && candidate.bytes == package.bytes;
        });
    if (packageMatch == listing.packages.end()) {
        return {false, false, "The package metadata is not part of the selected catalog listing.", {}};
    }
    std::error_code error;
    const auto archiveStatus = std::filesystem::symlink_status(archive, error);
    if (error || std::filesystem::is_symlink(archiveStatus) || !std::filesystem::is_regular_file(archiveStatus)) {
        return {false, false, "The downloaded package is not a regular file.", {}};
    }
    const std::uintmax_t actualBytes = std::filesystem::file_size(archive, error);
    if (error || actualBytes != package.bytes) {
        return {false, false, "The downloaded package size does not match the catalog.", {}};
    }
    const std::optional<Sha256Digest> expected = ParseSha256Hex(package.sha256);
    const std::optional<Sha256Digest> actual = HashFileSha256(archive);
    if (!expected.has_value() || !actual.has_value() || *expected != *actual) {
        return {false, false, "The downloaded package failed SHA-256 verification.", {}};
    }

    std::filesystem::create_directories(extensionsRoot, error);
    if (error) return {false, true, "Unable to create the extension root: " + error.message(), {}};
    const auto rootStatus = std::filesystem::symlink_status(extensionsRoot, error);
    if (error || std::filesystem::is_symlink(rootStatus) || !std::filesystem::is_directory(rootStatus))
        return {false, true, "The extension root must be a real directory, not a symbolic link.", {}};
    const std::filesystem::path stagingRoot = extensionsRoot / ".staging";
    std::filesystem::create_directories(stagingRoot, error);
    if (error) return {false, true, "Unable to create extension staging storage: " + error.message(), {}};
    const auto stagingRootStatus = std::filesystem::symlink_status(stagingRoot, error);
    if (error || std::filesystem::is_symlink(stagingRootStatus) || !std::filesystem::is_directory(stagingRootStatus))
        return {false, true, "The extension staging path must be a real directory.", {}};
    const std::filesystem::path staging = stagingRoot /
        (listing.id + "-" + std::to_string(Asset::GenerateAssetGuid().value));
    std::filesystem::create_directories(staging, error);
    if (error) return {false, true, "Unable to create extension staging directory: " + error.message(), {}};
    const auto discard = [&staging] { static_cast<void>(RemoveTree(staging)); };

    ArchiveLimits limits;
    limits.maximumTotalBytes = kMaximumExtensionCatalogPackageBytes;
    limits.maximumEntries = 50000U;
    const ArchiveExtractResult extracted = ExtractTarGz(archive, staging, limits);
    if (!extracted.extracted) {
        discard();
        return {false, true, "Extension extraction failed: " + extracted.message, {}};
    }
    std::filesystem::path manifestPath;
    std::string validationError;
    if (!HasOnlyRootManifest(staging, manifestPath, validationError) ||
        !ValidateManifest(staging, manifestPath, listing, package, validationError)) {
        discard();
        return {false, true, validationError, {}};
    }

    const std::filesystem::path destination = extensionsRoot / listing.id;
    const bool destinationExists = std::filesystem::exists(destination, error);
    if (error) {
        discard();
        return {false, true, "Unable to inspect the existing extension installation: " + error.message(), {}};
    }
    const std::filesystem::path previous = stagingRoot /
        (listing.id + "-" + std::to_string(Asset::GenerateAssetGuid().value) + ".previous");
    if (destinationExists) {
        const auto destinationStatus = std::filesystem::symlink_status(destination, error);
        if (error || std::filesystem::is_symlink(destinationStatus) || !std::filesystem::is_directory(destinationStatus)) {
            discard();
            return {false, true, "The existing extension destination is not a safe directory.", {}};
        }
        std::filesystem::rename(destination, previous, error);
        if (error) {
            discard();
            return {false, true, "Unable to stage the previous extension version: " + error.message(), {}};
        }
    }
    std::filesystem::rename(staging, destination, error);
    if (error) {
        if (destinationExists) {
            std::error_code restoreError;
            std::filesystem::rename(previous, destination, restoreError);
        }
        discard();
        return {false, true, "Unable to publish the extension: " + error.message(), {}};
    }
    if (destinationExists) static_cast<void>(RemoveTree(previous));
    return {true, true, "Installed extension " + listing.id + " " + listing.version + ".", destination};
}


ExtensionDownload::ExtensionDownload(std::unique_ptr<IHttpClient> client,
                                     ExtensionListing listing,
                                     ExtensionPackage package,
                                     std::filesystem::path extensionsRoot)
    : m_client(std::move(client)), m_listing(std::move(listing)),
      m_package(std::move(package)), m_extensionsRoot(std::move(extensionsRoot)) {
    m_total.store(m_package.bytes);
    m_worker = std::thread([this] { Run(); });
}

ExtensionDownload::~ExtensionDownload() {
    m_cancel.store(true);
    Wait();
}

void ExtensionDownload::Wait() {
    if (m_worker.joinable()) m_worker.join();
}

float ExtensionDownload::Progress() const noexcept {
    if (m_state.load() != State::Running) return 1.0F;
    const std::uint64_t total = m_total.load();
    return total == 0U ? 0.0F :
        std::min(1.0F, static_cast<float>(m_received.load()) / static_cast<float>(total));
}

std::string ExtensionDownload::Message() const {
    const std::lock_guard lock(m_messageMutex);
    return m_message;
}

void ExtensionDownload::Finish(const State state, std::string message) {
    {
        const std::lock_guard lock(m_messageMutex);
        m_message = std::move(message);
    }
    m_state.store(state);
}

void ExtensionDownload::Run() {
    const bool packageListed = std::any_of(m_listing.packages.begin(), m_listing.packages.end(),
        [this](const ExtensionPackage& candidate) {
            return candidate.platform == m_package.platform && candidate.url == m_package.url &&
                   candidate.sha256 == m_package.sha256 && candidate.bytes == m_package.bytes;
        });
    if (!m_client || !IsSafePluginId(m_listing.id) || !IsVersionText(m_listing.version) ||
        !packageListed || !IsSupportedPackagePlatform(m_package.platform) ||
        !IsSafeHttpsUrl(m_package.url) || !ParseSha256Hex(m_package.sha256).has_value() ||
        m_package.bytes == 0U || m_package.bytes > kMaximumExtensionCatalogPackageBytes) {
        Finish(State::Failed, "The extension download metadata is invalid.");
        return;
    }
    std::error_code error;
    std::filesystem::create_directories(m_extensionsRoot, error);
    if (error) {
        Finish(State::Failed, "Unable to prepare the extension root: " + error.message());
        return;
    }
    const auto rootStatus = std::filesystem::symlink_status(m_extensionsRoot, error);
    if (error || std::filesystem::is_symlink(rootStatus) || !std::filesystem::is_directory(rootStatus)) {
        Finish(State::Failed, "The extension root must be a real directory, not a symbolic link.");
        return;
    }
    const std::filesystem::path stagingRoot = m_extensionsRoot / ".staging";
    std::filesystem::create_directories(stagingRoot, error);
    if (error) {
        Finish(State::Failed, "Unable to prepare extension download storage: " + error.message());
        return;
    }
    const auto stagingStatus = std::filesystem::symlink_status(stagingRoot, error);
    if (error || std::filesystem::is_symlink(stagingStatus) || !std::filesystem::is_directory(stagingStatus)) {
        Finish(State::Failed, "The extension staging path must be a real directory.");
        return;
    }
    const std::filesystem::path archive = stagingRoot /
        (m_listing.id + "-" + std::to_string(Asset::GenerateAssetGuid().value) + ".download");
    const auto discard = [&archive] {
        std::error_code ignored;
        std::filesystem::remove(archive, ignored);
    };
    HttpRequest request;
    request.url = m_package.url;
    request.headers = {{"Accept", "application/octet-stream"},
                       {"User-Agent", "AfterlightEngine-ExtensionInstaller"}};
    const HttpResponse response = m_client->Download(
        request, archive, [this](const std::uint64_t received, const std::uint64_t total) {
            m_received.store(received);
            if (received > m_package.bytes || received > kMaximumExtensionCatalogPackageBytes ||
                (total != 0U && total > m_package.bytes)) {
                m_invalidSize.store(true);
                return false;
            }
            if (total != 0U) m_total.store(total);
            return !m_cancel.load();
        });
    if (m_invalidSize.load()) {
        discard();
        Finish(State::Failed, "The extension download exceeded its catalog-declared size.");
        return;
    }
    if (m_cancel.load()) {
        discard();
        Finish(State::Cancelled, "Extension download cancelled.");
        return;
    }
    if (!response.IsSuccess()) {
        discard();
        Finish(State::Failed, response.reached
            ? "Extension download returned HTTP " + std::to_string(response.status) + "."
            : "Extension download is offline: " + response.error);
        return;
    }
    const ExtensionInstallOutcome outcome =
        InstallExtensionPackage(archive, m_listing, m_package, m_extensionsRoot);
    discard();
    if (outcome.installed) m_installedDirectory = outcome.directory;
    Finish(outcome.installed ? State::Installed : State::Failed, outcome.message);
}

} // namespace AE::Online
