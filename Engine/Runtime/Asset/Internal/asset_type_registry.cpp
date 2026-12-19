// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "asset_type_registry.h"

#include <array>
#include <cctype>

namespace AE::Asset {
namespace {

struct EnvelopeExtensionEntry final {
    std::string_view normalizedExtension;
    AssetKind assetKind;
    AssetImportSourceKind importSourceKind;
    bool cookableContent;
};

constexpr std::array<EnvelopeExtensionEntry, 9> kEnvelopeExtensionTable{{
    {"aentity", AssetKind::Prefab, AssetImportSourceKind::PrefabEnvelope, true},
    {"aeprefab", AssetKind::Prefab, AssetImportSourceKind::PrefabEnvelope, true},
    {"aent", AssetKind::Prefab, AssetImportSourceKind::PrefabEnvelope, true},
    {"apfb", AssetKind::Prefab, AssetImportSourceKind::PrefabEnvelope, true},
    {"arig", AssetKind::Skeleton, AssetImportSourceKind::SkeletonEnvelope, true},
    {"astd", AssetKind::Material, AssetImportSourceKind::MaterialEnvelope, true},
    {"aorm", AssetKind::Texture, AssetImportSourceKind::TextureEnvelope, true},
    {"ashd", AssetKind::Shader, AssetImportSourceKind::ShaderEnvelope, true},
    {"acpp", AssetKind::Blueprint, AssetImportSourceKind::BlueprintEnvelope, true},
}};

constexpr std::array<std::string_view, 11> kBuiltInGenericEnvelopeExtensions{{
    "asset", "aentity", "aeprefab", "aent", "apfb", "arig", "acast", "astd", "aorm", "ashd", "acpp",
}};

constexpr std::array<std::string_view, 5> kCookableRuntimeTextExtensions{{
    "glsl",
    "vert",
    "frag",
    "comp",
    "glslinc",
}};

[[nodiscard]] const EnvelopeExtensionEntry* FindEnvelopeExtensionEntry(
    const std::string_view normalizedExtension) noexcept {
    for (const EnvelopeExtensionEntry& entry : kEnvelopeExtensionTable) {
        if (entry.normalizedExtension == normalizedExtension) {
            return &entry;
        }
    }
    return nullptr;
}

} // namespace

std::optional<std::string_view> CanonicalAssetExtensionForKind(const AssetKind kind) noexcept {
    switch (kind) {
        case AssetKind::Skeleton: return "arig";
        case AssetKind::Animation:
        case AssetKind::MotionMontage:
        case AssetKind::MontageLibrary: return "acast";
        case AssetKind::Material: return "astd";
        case AssetKind::Texture: return "asset";
        case AssetKind::Shader: return "ashd";
        case AssetKind::Blueprint: return "acpp";
        case AssetKind::Bundle:
        case AssetKind::Save: return std::nullopt;
        case AssetKind::Prefab: return kEntityAssetExtension.substr(1U);
        case AssetKind::Scene:
        case AssetKind::Blob:
        case AssetKind::Mesh:
        case AssetKind::DataTable:
        case AssetKind::Audio:
        case AssetKind::AnimationLibrary:
        case AssetKind::Font:
        case AssetKind::ParticleSystem:
        case AssetKind::PoseDatabase:
        case AssetKind::PoseRouter:
        case AssetKind::PoseTraversal:
        case AssetKind::PoseEnvironment:
        case AssetKind::PoseInteraction:
        case AssetKind::PoseTakedown:
        case AssetKind::PoseSchema: return "asset";
    }
    return std::nullopt;
}

std::optional<std::string_view> CanonicalAssetExtensionForExtension(const std::string_view extension) {
    const std::string normalized = NormalizeAssetExtension(extension);
    if (normalized == "asset") return "asset";
    if (normalized == "arig") return "arig";
    if (normalized == "acast") return "acast";
    if (normalized == "astd") return "astd";
    if (normalized == "aorm") return "asset";
    if (normalized == "ashd") return "ashd";
    if (normalized == "acpp") return "acpp";
    if (const auto* entry = FindEnvelopeExtensionEntry(normalized); entry != nullptr && entry->assetKind == AssetKind::Prefab) {
        return kEntityAssetExtension.substr(1U);
    }
    return std::nullopt;
}

std::string NormalizeAssetExtension(const std::string_view extension) {
    std::string_view trimmed = extension;
    if (!trimmed.empty() && trimmed.front() == '.') {
        trimmed.remove_prefix(1U);
    }
    std::string normalized;
    normalized.reserve(trimmed.size());
    for (const char character : trimmed) {
        normalized.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(character))));
    }
    return normalized;
}

std::string NormalizeAssetPathExtension(const std::filesystem::path& path) {
    return NormalizeAssetExtension(path.extension().string());
}

bool HasCanonicalAssetExtension(const std::filesystem::path& path, const AssetKind kind) {
    const auto extension = CanonicalAssetExtensionForKind(kind);
    return extension && NormalizeAssetPathExtension(path) == *extension;
}

std::optional<AssetKind> ExpectedAssetKindForExtension(const std::string_view extension) {
    const std::string normalized = NormalizeAssetExtension(extension);
    if (const EnvelopeExtensionEntry* const entry = FindEnvelopeExtensionEntry(normalized); entry != nullptr) {
        return entry->assetKind;
    }
    return std::nullopt;
}

std::optional<AssetKind> ExpectedAssetKindForPath(const std::filesystem::path& path) {
    const std::string extension = NormalizeAssetPathExtension(path);
    const auto expectedKind = ExpectedAssetKindForExtension(extension);
    if (extension != "asset" && extension != "acast" && !expectedKind.has_value()) return std::nullopt;
    const auto header = ReadAeFileHeader(path);
    if (!header.has_value()) return std::nullopt;

    const AssetKind actualKind = header->assetType;
    if (extension == "asset" || extension == "acast") {
        // Keep existing project library paths usable without renaming them or changing their GUIDs.
        // Only the AnimationLibrary kind has this read compatibility; new libraries use .asset.
        if (extension == "acast" && actualKind == AssetKind::AnimationLibrary) return actualKind;
        // Older entity prefabs shared .asset; do not relabel other .asset payloads.
        if (extension == "asset" && actualKind == AssetKind::Prefab) return actualKind;
        const auto canonicalExtension = CanonicalAssetExtensionForKind(actualKind);
        if (!canonicalExtension.has_value() || *canonicalExtension != extension) return std::nullopt;
        return actualKind;
    }

    // Specialized extensions (including legacy .aorm) must agree with the envelope header.
    if (!expectedKind.has_value() || *expectedKind != actualKind) return std::nullopt;
    return actualKind;
}

bool IsEntityAssetPath(const std::filesystem::path& path) {
    const std::string extension = NormalizeAssetPathExtension(path);
    if (extension != "asset" && ExpectedAssetKindForExtension(extension) != AssetKind::Prefab) return false;
    return ExpectedAssetKindForPath(path) == AssetKind::Prefab;
}

bool IsCookableNativeEnvelopeExtension(const std::string_view extension) {
    const std::string normalized = NormalizeAssetExtension(extension);
    if (normalized == "asset" || normalized == "acast") return true;
    return FindEnvelopeExtensionEntry(normalized) != nullptr;
}

bool IsCookableRuntimeTextExtension(const std::string_view extension) {
    const std::string normalized = NormalizeAssetExtension(extension);
    for (const std::string_view candidate : kCookableRuntimeTextExtensions) {
        if (candidate == normalized) {
            return true;
        }
    }
    return false;
}

bool IsCookableRuntimeExtension(const std::string_view extension) {
    return IsCookableNativeEnvelopeExtension(extension) || IsCookableRuntimeTextExtension(extension);
}

std::span<const std::string_view> GetBuiltInEnvelopeExtensions() noexcept {
    return kBuiltInGenericEnvelopeExtensions;
}

AssetImportSourceKind ClassifyImportSourceKindForExtension(const std::string_view extension) noexcept {
    const std::string normalized = NormalizeAssetExtension(extension);
    if (normalized == "txt") {
        return AssetImportSourceKind::PlainText;
    }
    if (normalized == "asset") return AssetImportSourceKind::GenericAssetEnvelope;
    if (normalized == "acast") return AssetImportSourceKind::AnimationEnvelope;
    if (const EnvelopeExtensionEntry* const entry = FindEnvelopeExtensionEntry(normalized);
        entry != nullptr && entry->importSourceKind != AssetImportSourceKind::Unknown) {
        return entry->importSourceKind;
    }
    if (normalized == "vert" || normalized == "frag" || normalized == "comp") {
        return AssetImportSourceKind::RawShader;
    }
    if (normalized == "fbx" || normalized == "obj" || normalized == "gltf" || normalized == "glb" ||
        normalized == "dae") {
        return AssetImportSourceKind::RawModel;
    }
    if (normalized == "png" || normalized == "jpg" || normalized == "jpeg" || normalized == "tga" ||
        normalized == "bmp" || normalized == "webp" || normalized == "hdr" || normalized == "exr") {
        return AssetImportSourceKind::RawTexture;
    }
    if (normalized == "material" || normalized == "mat" || normalized == "mtl") {
        return AssetImportSourceKind::RawMaterial;
    }
    if (normalized == "wav" || normalized == "ogg" || normalized == "mp3" || normalized == "flac" ||
        normalized == "aac" || normalized == "m4a" || normalized == "wma") {
        return AssetImportSourceKind::RawAudio;
    }
    if (normalized == "ttf" || normalized == "otf") {
        return AssetImportSourceKind::RawFont;
    }
    return AssetImportSourceKind::Unknown;
}

std::string_view AssetImportSourceKindLabel(const AssetImportSourceKind kind) noexcept {
    switch (kind) {
        case AssetImportSourceKind::GenericAssetEnvelope:
            return "assetEnvelope";
        case AssetImportSourceKind::PlainText:
            return "plainText";
        case AssetImportSourceKind::SceneEnvelope:
            return "sceneEnvelope";
        case AssetImportSourceKind::PrefabEnvelope:
            return "prefabEnvelope";
        case AssetImportSourceKind::MeshEnvelope:
            return "meshEnvelope";
        case AssetImportSourceKind::TextureEnvelope:
            return "textureEnvelope";
        case AssetImportSourceKind::ShaderEnvelope:
            return "shaderEnvelope";
        case AssetImportSourceKind::MaterialEnvelope:
            return "materialEnvelope";
        case AssetImportSourceKind::AnimationEnvelope:
            return "animationEnvelope";
        case AssetImportSourceKind::SkeletonEnvelope:
            return "skeletonEnvelope";
        case AssetImportSourceKind::AnimationLibraryEnvelope:
            return "animationLibraryEnvelope";
        case AssetImportSourceKind::FontEnvelope:
            return "fontEnvelope";
        case AssetImportSourceKind::MotionMontageEnvelope:
            return "motionMontageEnvelope";
        case AssetImportSourceKind::MontageLibraryEnvelope:
            return "montageLibraryEnvelope";
        case AssetImportSourceKind::BlueprintEnvelope:
            return "blueprintEnvelope";
        case AssetImportSourceKind::PoseDatabaseEnvelope:
            return "poseDatabaseEnvelope";
        case AssetImportSourceKind::PoseRouterEnvelope:
            return "poseRouterEnvelope";
        case AssetImportSourceKind::PoseTraversalEnvelope:
            return "poseTraversalEnvelope";
        case AssetImportSourceKind::PoseEnvironmentEnvelope:
            return "poseEnvironmentEnvelope";
        case AssetImportSourceKind::PoseInteractionEnvelope:
            return "poseInteractionEnvelope";
        case AssetImportSourceKind::PoseTakedownEnvelope:
            return "poseTakedownEnvelope";
        case AssetImportSourceKind::PoseSchemaEnvelope:
            return "poseSchemaEnvelope";
        case AssetImportSourceKind::ParticleSystemEnvelope:
            return "particleSystemEnvelope";
        case AssetImportSourceKind::DataTableEnvelope:
            return "dataTableEnvelope";
        case AssetImportSourceKind::AudioEnvelope:
            return "audioEnvelope";
        case AssetImportSourceKind::RawModel:
            return "rawModel";
        case AssetImportSourceKind::RawTexture:
            return "rawTexture";
        case AssetImportSourceKind::RawMaterial:
            return "rawMaterial";
        case AssetImportSourceKind::RawShader:
            return "rawShader";
        case AssetImportSourceKind::RawAudio:
            return "rawAudio";
        case AssetImportSourceKind::RawFont:
            return "rawFont";
        case AssetImportSourceKind::Unknown:
            return "unknown";
    }
    return "unknown";
}

} // namespace AE::Asset
