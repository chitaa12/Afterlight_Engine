// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "i_asset_importer.h"
#include "ae_file_envelope.h"

namespace AE::Asset {

/// Dot-prefixed canonical extension for a saved, instantiable Entity prefab.
inline constexpr std::string_view kEntityAssetExtension = ".aentity";

/// Returns the canonical extension for a recognized native asset format; unknown or retired extensions return nullopt.
[[nodiscard]] std::optional<std::string_view> CanonicalAssetExtensionForExtension(std::string_view extension);

/// Returns the canonical extension for an asset kind; container-only kinds return nullopt.
[[nodiscard]] std::optional<std::string_view> CanonicalAssetExtensionForKind(AssetKind kind) noexcept;

/// Strips an optional leading '.' and lowercases ASCII characters ("ASTD" / ".ASTD" -> "astd").
[[nodiscard]] std::string NormalizeAssetExtension(std::string_view extension);

/// Extracts and normalizes `path.extension()` without touching the filesystem.
[[nodiscard]] std::string NormalizeAssetPathExtension(const std::filesystem::path& path);

/// For new assets, the destination suffix must match the current format for the kind.
[[nodiscard]] bool HasCanonicalAssetExtension(const std::filesystem::path& path, AssetKind kind);

/// Maps specialized extensions to a fixed envelope kind. Generic `.asset` and `.acast` carry their
/// concrete AssetKind in the envelope header and therefore return `std::nullopt` here.
[[nodiscard]] std::optional<AssetKind> ExpectedAssetKindForExtension(std::string_view extension);

/// Resolves the concrete kind from the path; generic `.asset` and `.acast` read the envelope header.
[[nodiscard]] std::optional<AssetKind> ExpectedAssetKindForPath(const std::filesystem::path& path);

/// True for a valid Prefab envelope at .aentity or a compatible older entity path.
[[nodiscard]] bool IsEntityAssetPath(const std::filesystem::path& path);

/// True when `extension` (with or without leading '.', case-insensitive) names a native
/// envelope asset that ships in cooked project content (excludes internal save and bundle containers).
[[nodiscard]] bool IsCookableNativeEnvelopeExtension(std::string_view extension);

/// True when `extension` names a text/script/shader source file that ships in cooked project content
/// (`.glsl`, `.vert`, `.frag`, `.comp`, `.glslinc`).
[[nodiscard]] bool IsCookableRuntimeTextExtension(std::string_view extension);

/// True when `extension` names any cooked runtime content asset (native envelope or runtime text/shader).
[[nodiscard]] bool IsCookableRuntimeExtension(std::string_view extension);

/// Returns all normalized native envelope extensions that use generic deterministic envelope copy/re-import.
[[nodiscard]] std::span<const std::string_view> GetBuiltInEnvelopeExtensions() noexcept;

/// Classifies an extension (with or without leading '.', case-insensitive) into `AssetImportSourceKind`.
[[nodiscard]] AssetImportSourceKind ClassifyImportSourceKindForExtension(std::string_view extension) noexcept;

/// Canonical camelCase protocol label for an `AssetImportSourceKind` (used by EditorBridge and diagnostics).
[[nodiscard]] std::string_view AssetImportSourceKindLabel(AssetImportSourceKind kind) noexcept;

} // namespace AE::Asset
