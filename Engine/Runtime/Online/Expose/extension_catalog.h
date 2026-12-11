// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "http_client.h"

namespace AE::Online {

inline constexpr std::string_view kExtensionCatalogFormat = "aeextensioncatalog";
inline constexpr std::uint32_t kCurrentExtensionCatalogSchemaVersion = 1U;
inline constexpr std::size_t kMaximumExtensionCatalogBytes = 2U * 1024U * 1024U;
inline constexpr std::size_t kMaximumExtensionCatalogEntries = 512U;
inline constexpr std::size_t kMaximumExtensionPluginIdBytes = 64U;
inline constexpr std::uint64_t kMaximumExtensionCatalogPackageBytes = std::uint64_t{2} << 30U;

struct ExtensionCatalogSource final {
    std::string url;
};

struct ExtensionPackage final {
    std::string platform;
    std::string url;
    std::string sha256;
    std::uint64_t bytes = 0U;
};

struct ExtensionListing final {
    std::string id;
    std::string displayName;
    std::string description;
    std::string category;
    std::string version;
    std::string minimumEngineVersion;
    std::string author;
    std::string homepage;
    std::vector<ExtensionPackage> packages;
};

enum class ExtensionCatalogState : std::uint8_t { Online = 0, Offline, NotFound, Failed };

struct ExtensionCatalogResult final {
    ExtensionCatalogState state = ExtensionCatalogState::Offline;
    std::string message;
    std::vector<ExtensionListing> extensions;
};

/// Parses a bounded, versioned catalog. Invalid entries are skipped; a malformed envelope fails closed.
[[nodiscard]] std::vector<ExtensionListing> ParseExtensionCatalog(
    std::string_view json, std::string_view platform, std::string* errorMessage = nullptr);

/// Fetches a public catalog over HTTPS. No credentials are sent; unreachable services are Offline.
[[nodiscard]] ExtensionCatalogResult FetchExtensionCatalog(
    IHttpClient& client, const ExtensionCatalogSource& source, std::string_view platform);

} // namespace AE::Online
