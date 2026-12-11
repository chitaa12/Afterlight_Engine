// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "extension_catalog.h"

#include <algorithm>
#include <cctype>
#include <unordered_set>

#include <nlohmann/json.hpp>

namespace AE::Online {
namespace {
using Json = nlohmann::json;
constexpr std::string_view kCatalogAccept = "application/json";
constexpr std::size_t kMaximumIdBytes = kMaximumExtensionPluginIdBytes;
constexpr std::size_t kMaximumTextBytes = 512U;
constexpr std::uint64_t kMaximumPackageBytes = kMaximumExtensionCatalogPackageBytes;

[[nodiscard]] bool IsSafeId(const std::string& value) {
    return !value.empty() && value.size() <= kMaximumIdBytes &&
        std::all_of(value.begin(), value.end(), [](const unsigned char c) {
            return std::islower(c) != 0 || std::isdigit(c) != 0 || c == '.' || c == '-' || c == '_';
        });
}

[[nodiscard]] bool IsHttpsUrl(const std::string& value) {
    if (value.size() < 9U || value.size() > 2048U || !value.starts_with("https://")) return false;
    if (value.find_first_of("\r\n\t \\") != std::string::npos) return false;
    const std::size_t hostStart = 8U;
    const std::size_t hostEnd = value.find_first_of("/:?#", hostStart);
    const std::string_view host(value.data() + hostStart,
        (hostEnd == std::string::npos ? value.size() : hostEnd) - hostStart);
    return !host.empty() && host.find('@') == std::string_view::npos;
}

[[nodiscard]] bool IsSupportedPlatform(const std::string& value) {
    return value == "android-arm64-v8a" || value == "android-x86_64" ||
           value == "windows" || value == "linux";
}

[[nodiscard]] bool IsSha256(const std::string& value) {
    return value.size() == 64U && std::all_of(value.begin(), value.end(), [](const unsigned char c) {
        return std::isxdigit(c) != 0;
    });
}

[[nodiscard]] std::string BoundedString(const Json& object, const char* key, const std::size_t maximum) {
    if (!object.contains(key) || !object.at(key).is_string()) return {};
    std::string value = object.at(key).get<std::string>();
    if (value.size() > maximum || value.find('\0') != std::string::npos) return {};
    return value;
}

} // namespace

std::vector<ExtensionListing> ParseExtensionCatalog(const std::string_view json,
                                                     const std::string_view platform,
                                                     std::string* const errorMessage) {
    std::vector<ExtensionListing> output;
    if (json.empty() || json.size() > kMaximumExtensionCatalogBytes) {
        if (errorMessage) *errorMessage = "The extension catalog is empty or exceeds 2 MiB.";
        return output;
    }
    const Json document = Json::parse(json, nullptr, false);
    if (document.is_discarded() || !document.is_object() ||
        !document.contains("format") || !document.at("format").is_string() ||
        document.at("format").get<std::string>() != kExtensionCatalogFormat ||
        !document.contains("schemaVersion") || !document.at("schemaVersion").is_number_integer() ||
        document.at("schemaVersion").get<std::int64_t>() != kCurrentExtensionCatalogSchemaVersion ||
        !document.contains("extensions") || !document.at("extensions").is_array()) {
        if (errorMessage) *errorMessage = "The extension catalog envelope or schema version is invalid.";
        return output;
    }
    const Json& entries = document.at("extensions");
    if (entries.size() > kMaximumExtensionCatalogEntries) {
        if (errorMessage) *errorMessage = "The extension catalog contains too many entries.";
        return output;
    }

    std::unordered_set<std::string> seenIds;
    for (const Json& item : entries) {
        if (!item.is_object()) continue;
        ExtensionListing listing;
        listing.id = BoundedString(item, "id", kMaximumIdBytes);
        listing.displayName = BoundedString(item, "displayName", 128U);
        listing.description = BoundedString(item, "description", kMaximumTextBytes);
        listing.category = BoundedString(item, "category", 64U);
        listing.version = BoundedString(item, "version", 64U);
        listing.minimumEngineVersion = BoundedString(item, "minimumEngineVersion", 64U);
        listing.author = BoundedString(item, "author", 128U);
        listing.homepage = BoundedString(item, "homepage", 2048U);
        if (!IsSafeId(listing.id) || !seenIds.insert(listing.id).second ||
            listing.displayName.empty() || listing.version.empty() ||
            !item.contains("packages") || !item.at("packages").is_array()) continue;
        if (!listing.homepage.empty() && !IsHttpsUrl(listing.homepage)) continue;

        for (const Json& package : item.at("packages")) {
            if (!package.is_object()) continue;
            ExtensionPackage candidate;
            candidate.platform = BoundedString(package, "platform", 32U);
            candidate.url = BoundedString(package, "url", 2048U);
            candidate.sha256 = BoundedString(package, "sha256", 64U);
            if (package.contains("bytes") && package.at("bytes").is_number_unsigned())
                candidate.bytes = package.at("bytes").get<std::uint64_t>();
            else if (package.contains("bytes") && package.at("bytes").is_number_integer()) {
                const auto signedBytes = package.at("bytes").get<std::int64_t>();
                if (signedBytes > 0) candidate.bytes = static_cast<std::uint64_t>(signedBytes);
            }
            if (!IsSupportedPlatform(candidate.platform) || !IsHttpsUrl(candidate.url) || !IsSha256(candidate.sha256) ||
                candidate.bytes == 0U || candidate.bytes > kMaximumPackageBytes) continue;
            if (std::none_of(listing.packages.begin(), listing.packages.end(), [&](const ExtensionPackage& old) {
                    return old.platform == candidate.platform;
                })) listing.packages.push_back(std::move(candidate));
        }
        if (std::any_of(listing.packages.begin(), listing.packages.end(), [&](const ExtensionPackage& package) {
                return package.platform == platform;
            })) output.push_back(std::move(listing));
    }
    std::sort(output.begin(), output.end(), [](const ExtensionListing& a, const ExtensionListing& b) {
        return a.displayName < b.displayName;
    });
    return output;
}

ExtensionCatalogResult FetchExtensionCatalog(IHttpClient& client, const ExtensionCatalogSource& source,
                                               const std::string_view platform) {
    ExtensionCatalogResult result;
    if (!IsHttpsUrl(source.url)) {
        result.state = ExtensionCatalogState::Failed;
        result.message = "The extension catalog URL must use HTTPS.";
        return result;
    }
    HttpRequest request;
    request.url = source.url;
    request.headers = {{"Accept", std::string(kCatalogAccept)}, {"User-Agent", "AfterlightEngine-ExtensionCatalog"}};
    const HttpResponse response = client.Get(request);
    if (!response.reached) {
        result.state = ExtensionCatalogState::Offline;
        result.message = "Extension catalog is offline: " + response.error;
        return result;
    }
    if (response.status == 404L) {
        result.state = ExtensionCatalogState::NotFound;
        result.message = "The extension catalog was not found.";
        return result;
    }
    if (!response.IsSuccess()) {
        result.state = ExtensionCatalogState::Failed;
        result.message = "The extension catalog returned HTTP " + std::to_string(response.status) + ".";
        return result;
    }
    std::string error;
    result.extensions = ParseExtensionCatalog(response.body, platform, &error);
    if (!error.empty()) {
        result.state = ExtensionCatalogState::Failed;
        result.message = std::move(error);
        return result;
    }
    result.state = ExtensionCatalogState::Online;
    result.message = std::to_string(result.extensions.size()) + " compatible extensions found.";
    return result;
}

} // namespace AE::Online
