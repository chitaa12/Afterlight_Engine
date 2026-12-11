

#include "ae_file_envelope.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <fstream>
#include <limits>
#include <string>

#include "logging_macros.h"
#include "binary_buffer.h"

namespace AE::Asset {

namespace {

constexpr std::array<char, 4> kAeMagic{'A', 'E', '\0', '\0'};
constexpr std::uint32_t kEnvelopeVersion = 1;
constexpr std::uint32_t kCompressionMethodNone = 0;
constexpr std::uint64_t kMaximumPayloadBytes = kMaximumAeFilePayloadBytes;
constexpr std::size_t kEnvelopeHeaderBytes = kAeFileEnvelopeHeaderBytes;

[[nodiscard]] bool IsAssetKindValid(const std::uint32_t assetType) noexcept {
    return assetType >= static_cast<std::uint32_t>(AssetKind::Scene) &&
           assetType <= static_cast<std::uint32_t>(AssetKind::PoseSchema);
}

[[nodiscard]] std::string SourceDescription(const std::string_view sourceDescription) {
    return sourceDescription.empty() ? std::string{"<memory>"} : std::string{sourceDescription};
}

struct ParsedEnvelopeHeader final {
    AeFileHeader header;
    std::size_t payloadSize;
};

[[nodiscard]] std::optional<ParsedEnvelopeHeader> ParseEnvelopeHeader(
    const std::vector<std::byte>& envelope, const std::uint64_t fileSize, const std::string* const source) {
    if (envelope.size() < kAeMagic.size() ||
        std::memcmp(envelope.data(), kAeMagic.data(), kAeMagic.size()) != 0) {
        if (source != nullptr) AE_ERROR("AeFileEnvelope: \"{}\" is not a valid .aee file (bad magic)", *source);
        return std::nullopt;
    }

    std::size_t offset = kAeMagic.size();
    AeFileHeader header;
    std::uint32_t assetType = 0;
    std::uint64_t payloadLength = 0;
    if (!Utilities::ReadUint32LeFromBuffer(envelope, offset, header.version) ||
        !Utilities::ReadUint32LeFromBuffer(envelope, offset, assetType) ||
        !Utilities::ReadUint32LeFromBuffer(envelope, offset, header.compressionMethod) ||
        !Utilities::ReadUint64LeFromBuffer(envelope, offset, payloadLength)) {
        if (source != nullptr) AE_ERROR("AeFileEnvelope: \"{}\" has a truncated header", *source);
        return std::nullopt;
    }
    header.assetType = static_cast<AssetKind>(assetType);

    if (header.version != kEnvelopeVersion) {
        if (source != nullptr) AE_ERROR("AeFileEnvelope: \"{}\" has unsupported envelope version {}", *source, header.version);
        return std::nullopt;
    }
    if (!IsAssetKindValid(assetType)) {
        if (source != nullptr) AE_ERROR("AeFileEnvelope: \"{}\" has an invalid asset kind {}", *source, assetType);
        return std::nullopt;
    }
    if (header.compressionMethod != kCompressionMethodNone) {
        if (source != nullptr) AE_ERROR("AeFileEnvelope: \"{}\" uses unsupported compression method {}", *source,
                  header.compressionMethod);
        return std::nullopt;
    }
    if (payloadLength > kMaximumPayloadBytes || payloadLength > std::numeric_limits<std::size_t>::max() ||
        fileSize < offset || payloadLength > fileSize - offset) {
        if (source != nullptr) AE_ERROR("AeFileEnvelope: \"{}\" has an invalid or oversized payload length", *source);
        return std::nullopt;
    }

    return ParsedEnvelopeHeader{header, static_cast<std::size_t>(payloadLength)};
}

} // namespace

bool IsAeFilePayloadSizeValid(const std::size_t payloadBytes) noexcept {
    return payloadBytes <= kMaximumAeFilePayloadBytes;
}

std::vector<std::byte> EncodeAeFileEnvelope(const AssetKind assetType,
                                                const std::vector<std::byte>& payload) {
    if (!IsAeFilePayloadSizeValid(payload.size())) {
        return {};
    }
    std::vector<std::byte> envelope;
    envelope.reserve(kEnvelopeHeaderBytes + payload.size());
    const auto* const magicBytes = reinterpret_cast<const std::byte*>(kAeMagic.data());
    envelope.insert(envelope.end(), magicBytes, magicBytes + kAeMagic.size());
    // All header integers are little-endian by format: byte-identical to the old host-order
    // writes on every little-endian target (all of them), so existing .aee files decode unchanged.
    Utilities::AppendUint32Le(envelope, kEnvelopeVersion);
    Utilities::AppendUint32Le(envelope, static_cast<std::uint32_t>(assetType));
    Utilities::AppendUint32Le(envelope, kCompressionMethodNone);
    Utilities::AppendUint64Le(envelope, static_cast<std::uint64_t>(payload.size()));
    envelope.insert(envelope.end(), payload.begin(), payload.end());
    return envelope;
}

std::optional<std::pair<AeFileHeader, std::vector<std::byte>>>
DecodeAeFileEnvelope(const std::vector<std::byte>& envelope, const std::string_view sourceDescription) {
    const std::string source = SourceDescription(sourceDescription);
    const auto parsed = ParseEnvelopeHeader(envelope, envelope.size(), &source);
    if (!parsed) return std::nullopt;
    const auto begin = envelope.begin() + static_cast<std::ptrdiff_t>(kEnvelopeHeaderBytes);
    return std::make_pair(parsed->header, std::vector<std::byte>{
        begin, begin + static_cast<std::ptrdiff_t>(parsed->payloadSize)});
}

bool WriteAeFile(const std::filesystem::path& path, const AssetKind assetType,
                     const std::vector<std::byte>& payload) {
    if (!IsAeFilePayloadSizeValid(payload.size())) {
        AE_ERROR("AeFileEnvelope: refused oversized payload for {}", path.string());
        return false;
    }
    if (!IsAssetKindValid(static_cast<std::uint32_t>(assetType))) {
        AE_ERROR("AeFileEnvelope: refused to write \"{}\" with invalid asset kind {}", path.string(),
                  static_cast<std::uint32_t>(assetType));
        return false;
    }
    std::ofstream file(path, std::ios::binary);
    if (!file.is_open()) {
        AE_ERROR("AeFileEnvelope: failed to open \"{}\" for writing", path.string());
        return false;
    }

    const std::vector<std::byte> envelope = EncodeAeFileEnvelope(assetType, payload);
    file.write(reinterpret_cast<const char*>(envelope.data()), static_cast<std::streamsize>(envelope.size()));
    if (!file.good()) {
        AE_ERROR("AeFileEnvelope: failed to write \"{}\": stream error after write", path.string());
        return false;
    }
    return true;
}

std::optional<AeFileHeader> ReadAeFileHeader(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file.is_open()) {
        return std::nullopt;
    }
    std::uint64_t payloadBytes = 0U;
    return ReadAeFileHeader(file, payloadBytes);
}

std::optional<AeFileHeader> ReadAeFileHeader(std::istream& stream, std::uint64_t& payloadBytes) {
    stream.seekg(0, std::ios::end);
    const std::streamoff fileSize = stream.tellg();
    if (fileSize < static_cast<std::streamoff>(kEnvelopeHeaderBytes) ||
        static_cast<std::uint64_t>(fileSize) > kEnvelopeHeaderBytes + kMaximumPayloadBytes) {
        return std::nullopt;
    }

    std::vector<std::byte> bytes(kEnvelopeHeaderBytes);
    stream.seekg(0, std::ios::beg);
    stream.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    if (!stream) {
        return std::nullopt;
    }
    const auto parsed = ParseEnvelopeHeader(bytes, static_cast<std::uint64_t>(fileSize), nullptr);
    if (!parsed) {
        return std::nullopt;
    }
    payloadBytes = parsed->payloadSize;
    return parsed->header;
}

std::optional<std::pair<AeFileHeader, std::vector<std::byte>>>
ReadAeFile(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file.is_open()) {
        AE_ERROR("AeFileEnvelope: failed to open \"{}\" for reading", path.string());
        return std::nullopt;
    }

    const std::streamoff fileSize = file.tellg();
    if (fileSize < 0 || static_cast<std::uint64_t>(fileSize) >
                            kEnvelopeHeaderBytes + kMaximumPayloadBytes) {
        AE_ERROR("AeFileEnvelope: \"{}\" has an invalid or oversized payload length", path.string());
        return std::nullopt;
    }

    // Validate a small header before allocating, then read directly into the returned storage.
    // Mesh and animation reads previously held both the complete file and a duplicate payload.
    const auto headerBytes = std::min(static_cast<std::size_t>(fileSize), kEnvelopeHeaderBytes);
    std::vector<std::byte> bytes(headerBytes);
    file.seekg(0, std::ios::beg);
    if (!bytes.empty() && !file.read(reinterpret_cast<char*>(bytes.data()),
                                    static_cast<std::streamsize>(bytes.size()))) {
        AE_ERROR("AeFileEnvelope: \"{}\" could not be read completely", path.string());
        return std::nullopt;
    }
    const std::string source = path.string();
    const auto parsed = ParseEnvelopeHeader(bytes, static_cast<std::uint64_t>(fileSize), &source);
    if (!parsed) return std::nullopt;
    std::vector<std::byte> payload(parsed->payloadSize);
    if (!payload.empty() && !file.read(reinterpret_cast<char*>(payload.data()),
                                      static_cast<std::streamsize>(payload.size()))) {
        AE_ERROR("AeFileEnvelope: \"{}\" could not be read completely", source);
        return std::nullopt;
    }
    return std::make_pair(parsed->header, std::move(payload));
}

} // namespace AE::Asset
