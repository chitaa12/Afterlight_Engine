// Copyright (c) 2026 Westward Studio. All Rights Reserved.


#include "ae_file_envelope.h"
#include "asset_type_registry.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "log_sink.h"
#include "logger.h"

namespace AE::Asset::Tests {
namespace {

[[nodiscard]] std::vector<std::byte> MakePayload(std::string_view text) {
    const auto* const bytes = reinterpret_cast<const std::byte*>(text.data());
    return std::vector<std::byte>(bytes, bytes + text.size());
}

TEST(AeFileEnvelopeTest, IsAeFilePayloadSizeValid_EnforcesMaximumWithoutAllocation) {
    EXPECT_TRUE(IsAeFilePayloadSizeValid(kMaximumAeFilePayloadBytes));
    EXPECT_FALSE(IsAeFilePayloadSizeValid(kMaximumAeFilePayloadBytes + 1U));
    EXPECT_FALSE(IsAeFilePayloadSizeValid(std::numeric_limits<std::size_t>::max()));
}

TEST(AeFileEnvelopeTest, WriteThenRead_RoundTripsPayloadAndAssetKind) {
    const std::filesystem::path path = "ae_file_envelope_tests_roundtrip.aeblob";
    std::filesystem::remove(path);

    const std::vector<std::byte> payload = MakePayload("hello universe");
    ASSERT_TRUE(WriteAeFile(path, AssetKind::Blob, payload));

    const auto result = ReadAeFile(path);
    ASSERT_TRUE(result.has_value());
    EXPECT_EQ(result->first.assetType, AssetKind::Blob);
    EXPECT_EQ(result->first.compressionMethod, 0U);
    EXPECT_EQ(result->second, payload);

    std::filesystem::remove(path);
}

TEST(AeFileEnvelopeTest, ReadHeader_ReportsKindWithoutLoadingPayload) {
    const std::filesystem::path path = "ae_file_envelope_tests_header.asset";
    std::filesystem::remove(path);
    ASSERT_TRUE(WriteAeFile(path, AssetKind::Mesh, MakePayload("large payload placeholder")));
    const auto header = ReadAeFileHeader(path);
    ASSERT_TRUE(header.has_value());
    EXPECT_EQ(header->assetType, AssetKind::Mesh);
    EXPECT_EQ(header->version, 1U);
    EXPECT_EQ(header->compressionMethod, 0U);
    std::filesystem::remove(path);
}

TEST(AeFileEnvelopeTest, ReadHeader_RejectsTruncatedDeclaredPayload) {
    const std::filesystem::path path = "ae_file_envelope_tests_header_truncated.asset";
    std::filesystem::remove(path);
    ASSERT_TRUE(WriteAeFile(path, AssetKind::Mesh, MakePayload("payload")));
    std::filesystem::resize_file(path, kAeFileEnvelopeHeaderBytes);
    EXPECT_FALSE(ReadAeFileHeader(path).has_value());
    std::filesystem::remove(path);
}

TEST(AeFileEnvelopeTest, DiskReaderMatchesMemoryDecoderAndIgnoresTrailingBytes) {
    const std::filesystem::path path = "ae_file_envelope_tests_trailing_bytes.asset";
    auto payload = MakePayload("mesh-contents");
    auto envelope = EncodeAeFileEnvelope(AssetKind::Mesh, payload);
    envelope.insert(envelope.end(), 37, std::byte{0xA5});
    {
        std::ofstream file(path, std::ios::binary | std::ios::trunc);
        file.write(reinterpret_cast<const char*>(envelope.data()), static_cast<std::streamsize>(envelope.size()));
        ASSERT_TRUE(file.good());
    }
    const auto fromDisk = ReadAeFile(path);
    const auto fromMemory = DecodeAeFileEnvelope(envelope);
    ASSERT_TRUE(fromDisk);
    ASSERT_TRUE(fromMemory);
    EXPECT_EQ(fromDisk->first.assetType, fromMemory->first.assetType);
    EXPECT_EQ(fromDisk->second, payload);
    EXPECT_EQ(fromDisk->second, fromMemory->second);
    {
        std::ifstream stream(path, std::ios::binary);
        std::uint64_t payloadBytes = 0;
        const auto header = ReadAeFileHeader(stream, payloadBytes);
        ASSERT_TRUE(header);
        EXPECT_EQ(header->assetType, AssetKind::Mesh);
        EXPECT_EQ(payloadBytes, payload.size());
        EXPECT_EQ(stream.tellg(), static_cast<std::streamoff>(kAeFileEnvelopeHeaderBytes));
    }
    std::filesystem::remove(path);
}

TEST(AeFileEnvelopeTest, DiskReaderRejectsTruncatedPayloadBeforeReturningData) {
    const std::filesystem::path path = "ae_file_envelope_tests_short_payload.acast";
    ASSERT_TRUE(WriteAeFile(path, AssetKind::Animation, MakePayload("animation")));
    std::filesystem::resize_file(path, kAeFileEnvelopeHeaderBytes + 1U);
    EXPECT_FALSE(ReadAeFile(path));
    EXPECT_FALSE(ReadAeFileHeader(path));
    std::filesystem::remove(path);
}

TEST(AeFileEnvelopeTest, WriteThenRead_EmptyPayload_RoundTrips) {
    const std::filesystem::path path = "ae_file_envelope_tests_empty.aeblob";
    std::filesystem::remove(path);

    ASSERT_TRUE(WriteAeFile(path, AssetKind::Bundle, {}));
    const auto result = ReadAeFile(path);
    ASSERT_TRUE(result.has_value());
    EXPECT_EQ(result->first.assetType, AssetKind::Bundle);
    EXPECT_TRUE(result->second.empty());

    std::filesystem::remove(path);
}

TEST(AeFileEnvelopeTest, WriteThenRead_SaveAssetKind_RoundTrips) {
    const std::filesystem::path path = "ae_file_envelope_tests_save.aesave";
    std::filesystem::remove(path);

    const std::vector<std::byte> payload = MakePayload("save payload bytes");
    ASSERT_TRUE(WriteAeFile(path, AssetKind::Save, payload));

    const auto result = ReadAeFile(path);
    ASSERT_TRUE(result.has_value());
    EXPECT_EQ(result->first.assetType, AssetKind::Save);
    EXPECT_EQ(result->second, payload);

    std::filesystem::remove(path);
}

TEST(AeFileEnvelopeTest, ReadAeFile_MissingFile_ReturnsNulloptAndLogsError) {
    Debug::Logger logger;
    logger.Init(Debug::LogLevel::Trace);
    auto memorySink = std::make_unique<Debug::MemorySink>();
    Debug::MemorySink* const memorySinkPtr = memorySink.get();
    logger.AddSink(std::move(memorySink));

    const auto result = ReadAeFile("ae_file_envelope_tests_nonexistent.aeblob");
    EXPECT_FALSE(result.has_value());

    const std::vector<Debug::LogMessage> messages = memorySinkPtr->GetMessages();
    const bool foundError =
        std::any_of(messages.begin(), messages.end(), [](const Debug::LogMessage& message) {
            return message.level == Debug::LogLevel::Error;
        });
    EXPECT_TRUE(foundError);

    logger.Shutdown();
}

TEST(AeFileEnvelopeTest, ReadAeFile_BadMagic_ReturnsNulloptAndLogsError) {
    const std::filesystem::path path = "ae_file_envelope_tests_bad_magic.aeblob";
    {
        std::ofstream file(path, std::ios::binary);
        file << "NOT A VALID AE FILE";
    }

    Debug::Logger logger;
    logger.Init(Debug::LogLevel::Trace);
    auto memorySink = std::make_unique<Debug::MemorySink>();
    Debug::MemorySink* const memorySinkPtr = memorySink.get();
    logger.AddSink(std::move(memorySink));

    const auto result = ReadAeFile(path);
    EXPECT_FALSE(result.has_value());

    const std::vector<Debug::LogMessage> messages = memorySinkPtr->GetMessages();
    const bool foundError =
        std::any_of(messages.begin(), messages.end(), [](const Debug::LogMessage& message) {
            return message.level == Debug::LogLevel::Error &&
                   message.message.contains("bad magic");
        });
    EXPECT_TRUE(foundError);

    logger.Shutdown();
    std::filesystem::remove(path);
}

TEST(AeFileEnvelopeTest, WriteAeFile_InvalidAssetKindPreservesExistingDestination) {
    const std::filesystem::path path = "ae_file_envelope_tests_invalid_write_kind.aeblob";
    std::filesystem::remove(path);
    const std::vector<std::byte> originalPayload = MakePayload("original");
    ASSERT_TRUE(WriteAeFile(path, AssetKind::Blob, originalPayload));

    EXPECT_FALSE(WriteAeFile(path, static_cast<AssetKind>(0xFFFFFFFFU), MakePayload("replacement")));
    const auto result = ReadAeFile(path);
    ASSERT_TRUE(result.has_value());
    EXPECT_EQ(result->first.assetType, AssetKind::Blob);
    EXPECT_EQ(result->second, originalPayload);
    std::filesystem::remove(path);
}

TEST(AeFileEnvelopeTest, ReadAeFile_InvalidAssetKind_ReturnsNullopt) {
    const std::filesystem::path path = "ae_file_envelope_tests_bad_asset_kind.aeblob";
    std::filesystem::remove(path);
    ASSERT_TRUE(WriteAeFile(path, AssetKind::Blob, MakePayload("data")));

    {
        std::fstream file(path, std::ios::binary | std::ios::in | std::ios::out);
        ASSERT_TRUE(file.is_open());
        const std::uint32_t invalidAssetKind = 0xFFFFFFFFU;
        file.seekp(8);
        file.write(reinterpret_cast<const char*>(&invalidAssetKind), sizeof(invalidAssetKind));
    }

    EXPECT_FALSE(ReadAeFile(path).has_value());
    std::filesystem::remove(path);
}

TEST(AeFileEnvelopeTest, ReadAeFile_UnsupportedCompression_ReturnsNulloptAndLogsError) {
    const std::filesystem::path path = "ae_file_envelope_tests_bad_compression.aeblob";
    std::filesystem::remove(path);
    ASSERT_TRUE(WriteAeFile(path, AssetKind::Blob, MakePayload("data")));

    // Corrupt the compressionMethod field (bytes [12, 16) - magic[4] + version[4] + assetType[4])
    // to a never-implemented value, simulating a future/unsupported file.
    {
        std::fstream file(path, std::ios::binary | std::ios::in | std::ios::out);
        ASSERT_TRUE(file.is_open());
        const std::uint32_t badCompression = 99;
        file.seekp(12);
        file.write(reinterpret_cast<const char*>(&badCompression), sizeof(badCompression));
    }

    Debug::Logger logger;
    logger.Init(Debug::LogLevel::Trace);
    auto memorySink = std::make_unique<Debug::MemorySink>();
    Debug::MemorySink* const memorySinkPtr = memorySink.get();
    logger.AddSink(std::move(memorySink));

    const auto result = ReadAeFile(path);
    EXPECT_FALSE(result.has_value());

    const std::vector<Debug::LogMessage> messages = memorySinkPtr->GetMessages();
    const bool foundError =
        std::any_of(messages.begin(), messages.end(), [](const Debug::LogMessage& message) {
            return message.level == Debug::LogLevel::Error &&
                   message.message.contains("compression");
        });
    EXPECT_TRUE(foundError);

    logger.Shutdown();
    std::filesystem::remove(path);
}

TEST(AeFileEnvelopeTest, ReadAeFile_OversizedDeclaredPayload_ReturnsNulloptWithoutAllocating) {
    const std::filesystem::path path = "ae_file_envelope_tests_oversized_payload.aeblob";
    std::filesystem::remove(path);
    ASSERT_TRUE(WriteAeFile(path, AssetKind::Blob, {}));

    {
        std::fstream file(path, std::ios::binary | std::ios::in | std::ios::out);
        ASSERT_TRUE(file.is_open());
        const std::uint64_t oversizedPayload = std::numeric_limits<std::uint64_t>::max();
        file.seekp(16);
        file.write(reinterpret_cast<const char*>(&oversizedPayload), sizeof(oversizedPayload));
    }

    EXPECT_FALSE(ReadAeFile(path).has_value());
    std::filesystem::remove(path);
}


TEST(AssetTypeRegistryTest, TextureUsesGenericAssetExtensionAndRetainsLegacyReadSupport) {
    EXPECT_EQ(CanonicalAssetExtensionForKind(AssetKind::Texture), "asset");
    EXPECT_EQ(CanonicalAssetExtensionForKind(AssetKind::Mesh), "asset");
    EXPECT_EQ(CanonicalAssetExtensionForKind(AssetKind::Skeleton), "arig");
    EXPECT_EQ(CanonicalAssetExtensionForKind(AssetKind::Animation), "acast");
    EXPECT_EQ(CanonicalAssetExtensionForExtension("aorm"), "asset");
    EXPECT_EQ(ExpectedAssetKindForExtension("aorm"), AssetKind::Texture);
}

TEST(AssetTypeRegistryTest, TextureAssetEnvelopeIsResolvedFromHeader) {
    const std::filesystem::path path = "ae_file_envelope_tests_texture.asset";
    std::filesystem::remove(path);
    ASSERT_TRUE(WriteAeFile(path, AssetKind::Texture, MakePayload("texture payload")));
    EXPECT_EQ(ExpectedAssetKindForPath(path), AssetKind::Texture);
    std::filesystem::remove(path);
}

TEST(AssetTypeRegistryTest, EveryCanonicalAssetKindResolvesFromItsEnvelope) {
    constexpr std::array<std::pair<AssetKind, std::string_view>, 24> kCases{{
        {AssetKind::Scene, "asset"}, {AssetKind::Prefab, "aentity"}, {AssetKind::Blob, "asset"},
        {AssetKind::Mesh, "asset"}, {AssetKind::Texture, "asset"}, {AssetKind::Shader, "ashd"},
        {AssetKind::Material, "astd"}, {AssetKind::DataTable, "asset"}, {AssetKind::Audio, "asset"},
        {AssetKind::Animation, "acast"}, {AssetKind::Skeleton, "arig"},
        {AssetKind::AnimationLibrary, "asset"}, {AssetKind::Font, "asset"},
        {AssetKind::MotionMontage, "acast"}, {AssetKind::MontageLibrary, "acast"},
        {AssetKind::Blueprint, "acpp"}, {AssetKind::ParticleSystem, "asset"},
        {AssetKind::PoseDatabase, "asset"}, {AssetKind::PoseRouter, "asset"},
        {AssetKind::PoseTraversal, "asset"}, {AssetKind::PoseEnvironment, "asset"},
        {AssetKind::PoseInteraction, "asset"}, {AssetKind::PoseTakedown, "asset"},
        {AssetKind::PoseSchema, "asset"},
    }};

    std::size_t index = 0U;
    for (const auto& [kind, extension] : kCases) {
        const std::filesystem::path path =
            "ae_file_envelope_registry_" + std::to_string(index++) + "." + std::string{extension};
        std::filesystem::remove(path);
        ASSERT_TRUE(WriteAeFile(path, kind, MakePayload("registry payload"))) << path.string();
        EXPECT_EQ(CanonicalAssetExtensionForKind(kind), extension) << path.string();
        EXPECT_EQ(ExpectedAssetKindForPath(path), kind) << path.string();
        std::filesystem::remove(path);
    }

    EXPECT_EQ(CanonicalAssetExtensionForKind(AssetKind::Bundle), std::nullopt);
    EXPECT_EQ(CanonicalAssetExtensionForKind(AssetKind::Save), std::nullopt);
}

TEST(AssetTypeRegistryTest, ExistingAnimationLibraryAcastRemainsReadableByKind) {
    const std::filesystem::path oldPath = "ae_file_envelope_older_library.acast";
    ASSERT_TRUE(WriteAeFile(oldPath, AssetKind::AnimationLibrary, MakePayload("library")));
    EXPECT_EQ(ExpectedAssetKindForPath(oldPath), AssetKind::AnimationLibrary);
    EXPECT_EQ(CanonicalAssetExtensionForKind(AssetKind::AnimationLibrary), "asset");
    std::filesystem::remove(oldPath);
}

TEST(AssetTypeRegistryTest, RejectsEnvelopeKindThatDoesNotMatchItsExtension) {
    const std::array<std::pair<std::filesystem::path, AssetKind>, 7> cases{{
        {"ae_file_envelope_wrong_generic.asset", AssetKind::Animation},
        {"ae_file_envelope_wrong_animation.acast", AssetKind::Mesh},
        {"ae_file_envelope_wrong_rig.arig", AssetKind::Texture},
        {"ae_file_envelope_wrong_legacy_texture.aorm", AssetKind::Mesh},
        {"ae_file_envelope_wrong_entity.aentity", AssetKind::Scene},
        {"ae_file_envelope_wrong_entity.aent", AssetKind::Texture},
        {"ae_file_envelope_wrong_entity.aeprefab", AssetKind::Mesh},
    }};
    for (const auto& [path, kind] : cases) {
        std::filesystem::remove(path);
        ASSERT_TRUE(WriteAeFile(path, kind, MakePayload("wrong kind")));
        EXPECT_EQ(ExpectedAssetKindForPath(path), std::nullopt) << path.string();
        EXPECT_FALSE(IsEntityAssetPath(path)) << path.string();
        std::filesystem::remove(path);
    }
}

TEST(AssetTypeRegistryTest, ExistingEntityPrefabExtensionsAndGenericPrefabRemainReadable) {
    for (const std::string_view ext : {".aentity", ".aeprefab", ".aent", ".apfb", ".asset", ".AENTITY"}) {
        const std::filesystem::path path = "ae_legacy_prefab_registry" + std::string(ext);
        ASSERT_TRUE(WriteAeFile(path, AssetKind::Prefab, MakePayload("legacy prefab")));
        EXPECT_TRUE(IsEntityAssetPath(path)) << ext;
        EXPECT_EQ(ExpectedAssetKindForPath(path), AssetKind::Prefab) << ext;
        EXPECT_TRUE(IsCookableNativeEnvelopeExtension(ext)) << ext;
        std::filesystem::remove(path);
    }
    const std::filesystem::path unrelated = "ae_entity_filter_texture.asset";
    ASSERT_TRUE(WriteAeFile(unrelated, AssetKind::Texture, MakePayload("texture")));
    EXPECT_EQ(ExpectedAssetKindForPath(unrelated), AssetKind::Texture);
    EXPECT_FALSE(IsEntityAssetPath(unrelated));
    std::filesystem::remove(unrelated);
}

TEST(AssetTypeRegistryTest, LegacyAormTextureEnvelopeRemainsReadable) {
    const std::filesystem::path path = "ae_file_envelope_legacy_texture.aorm";
    std::filesystem::remove(path);
    ASSERT_TRUE(WriteAeFile(path, AssetKind::Texture, MakePayload("legacy texture")));
    EXPECT_EQ(ExpectedAssetKindForPath(path), AssetKind::Texture);
    EXPECT_EQ(CanonicalAssetExtensionForExtension("aorm"), "asset");
    std::filesystem::remove(path);
}

} // namespace
} // namespace AE::Asset::Tests
