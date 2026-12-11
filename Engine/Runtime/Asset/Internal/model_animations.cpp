// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#include "model_animations.h"
#include "model_payload_reader.h"

#include "ae_file_envelope.h"
#include "logging_macros.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <optional>
#include <span>
#include <string_view>
#include <utility>

namespace AE::Asset {
namespace {

// Layout, at the end of a mesh payload:
//   section: u32 tag 'UVAN', u32 version (2), u32 count, u64 source stamp,
//            count x { u32 nameBytes, name, f64 durationSeconds, u32 payloadBytes, clip payload }
//   footer:  u64 offset of the section, u32 tag 'UVAN'
constexpr std::uint32_t kVersion = 2U;
constexpr std::size_t kFooterBytes = sizeof(std::uint64_t) + sizeof(std::uint32_t);

template <class T>
void Append(std::vector<std::byte>& out, const T value) {
    std::byte bytes[sizeof(T)];
    std::memcpy(bytes, &value, sizeof(T));
    out.insert(out.end(), bytes, bytes + sizeof(T));
}

template <class T>
[[nodiscard]] bool Read(const std::vector<std::byte>& in, std::size_t& at, T& value) {
    if (at > in.size() || in.size() - at < sizeof(T)) {
        return false;
    }
    std::memcpy(&value, in.data() + at, sizeof(T));
    at += sizeof(T);
    return true;
}

/// Where the takes section starts in `payload`, or nullopt when it has none.
[[nodiscard]] std::optional<std::size_t> SectionStart(const std::vector<std::byte>& payload) {
    if (payload.size() < kFooterBytes) {
        return std::nullopt;
    }
    std::size_t at = payload.size() - kFooterBytes;
    std::uint64_t offset = 0U;
    std::uint32_t tag = 0U;
    if (!Read(payload, at, offset) || !Read(payload, at, tag) || tag != kModelAnimationSectionTag ||
        offset + sizeof(std::uint32_t) > payload.size() - kFooterBytes) {
        return std::nullopt;
    }
    std::size_t check = static_cast<std::size_t>(offset);
    std::uint32_t head = 0U;
    if (!Read(payload, check, head) || head != kModelAnimationSectionTag) {
        return std::nullopt;
    }
    return static_cast<std::size_t>(offset);
}

struct Take final {
    std::string name;
    double duration = 0.0;
    std::size_t payloadAt = 0U;
    std::uint32_t payloadBytes = 0U;
};

// A model is an uncompressed envelope. The section and each clip have independent lengths;
// opening an Entity or listing its takes must not materialize every clip in the file.
class ModelInput final {
public:
    explicit ModelInput(const std::filesystem::path& path) {
        std::error_code error;
        if (!std::filesystem::is_regular_file(path, error)) return;
        stream.open(path, std::ios::binary);
        if (!stream) return;
        const auto header = ReadAeFileHeader(stream, size);
        if (!header) return;
        if (header->assetType != AssetKind::Mesh) { wrongKind = header->assetType; return; }
        limit = geometryBytes = size;
        valid = true;
        if (size < kFooterBytes) return;
        const std::uint64_t end = size - kFooterBytes;
        std::uint64_t offset = 0;
        std::uint32_t footerTag = 0, sectionTag = 0;
        if (!Seek(end) || !ReadValue(offset) || !ReadValue(footerTag)) { valid = false; return; }
        if (footerTag != kModelAnimationSectionTag || offset > end || end - offset < sizeof(sectionTag)) return;
        if (!Seek(offset) || !ReadValue(sectionTag)) { valid = false; return; }
        if (sectionTag == kModelAnimationSectionTag) geometryBytes = offset;
    }

    bool Geometry(const std::filesystem::path& path, std::vector<std::byte>& result) {
        if (wrongKind) {
            AE_ERROR("MeshAsset: \"{}\" is not a mesh file (asset type {})", path.string(), static_cast<std::uint32_t>(*wrongKind));
            return false;
        }
        if (!valid || !Seek(0)) {
            AE_ERROR("MeshAsset: could not read mesh geometry from {}", path.string());
            return false;
        }
        result.resize(static_cast<std::size_t>(geometryBytes));
        return Bytes(result.data(), result.size());
    }

    bool Index(std::vector<Take>& takes, std::uint64_t& stamp) {
        if (!valid) return false;
        if (geometryBytes == size) return true;
        // The footer is never clip data. Reject a length that extends even one byte into it.
        limit = size - kFooterBytes;
        std::uint32_t version = 0, count = 0;
        if (!Seek(geometryBytes + sizeof(std::uint32_t)) || !ReadValue(version) ||
            version < 1U || version > kVersion || !ReadValue(count) || count > 65536U ||
            (version >= 2U && !ReadValue(stamp))) return false;
        for (std::uint32_t i = 0; i < count; ++i) {
            Take take;
            std::uint32_t nameBytes = 0;
            if (!ReadValue(nameBytes) || nameBytes > 4096U || nameBytes > limit - pos) return false;
            take.name.resize(nameBytes);
            if (!Bytes(take.name.data(), nameBytes) || !ReadValue(take.duration) ||
                !ReadValue(take.payloadBytes) || take.payloadBytes > limit - pos) return false;
            take.payloadAt = static_cast<std::size_t>(pos);
            if (!Seek(pos + take.payloadBytes)) return false;
            takes.push_back(std::move(take));
        }
        return true;
    }

    bool Payload(const Take& take, std::vector<std::byte>& result) {
        if (take.payloadBytes > kMaximumAnimationAssetPayloadBytes || !Seek(take.payloadAt)) return false;
        result.resize(take.payloadBytes);
        return Bytes(result.data(), result.size());
    }

private:
    bool Seek(std::uint64_t at) {
        if (at > limit) return false;
        stream.seekg(static_cast<std::streamoff>(kAeFileEnvelopeHeaderBytes + at));
        pos = at;
        return static_cast<bool>(stream);
    }
    bool Bytes(void* dest, std::size_t count) {
        if (count > limit - pos) return false;
        if (count != 0 && !stream.read(static_cast<char*>(dest), static_cast<std::streamsize>(count))) return false;
        pos += count;
        return true;
    }
    template <class T> bool ReadValue(T& v) { return Bytes(&v, sizeof(T)); }

    std::ifstream stream;
    std::uint64_t size = 0, geometryBytes = 0, pos = 0, limit = 0;
    std::optional<AssetKind> wrongKind;
    bool valid = false;
};

[[nodiscard]] std::optional<std::vector<std::byte>> ReadMeshPayload(const std::filesystem::path& model) {
    auto file = ReadAeFile(model);
    if (!file.has_value() || file->first.assetType != AssetKind::Mesh) {
        return std::nullopt;
    }
    return std::move(file->second);
}

} // namespace

bool ReadModelGeometryPayload(const std::filesystem::path& model, std::vector<std::byte>& geometry) {
    return ModelInput(model).Geometry(model, geometry);
}

std::vector<ModelAnimationEntry> ListModelAnimations(const std::filesystem::path& model) {
    ModelInput file(model);
    std::vector<Take> takes;
    std::uint64_t stamp = 0;
    if (!file.Index(takes, stamp)) return {};
    std::vector<ModelAnimationEntry> out;
    out.reserve(takes.size());
    for (Take& take : takes) out.push_back({std::move(take.name), take.duration});
    return out;
}

bool LoadModelAnimation(const std::filesystem::path& model, const std::string& name, AnimationClipAsset& outClip) {
    ModelInput file(model);
    std::vector<Take> takes;
    std::uint64_t stamp = 0;
    if (!file.Index(takes, stamp)) return false;
    std::vector<std::byte> bytes;
    for (const Take& take : takes) {
        if (take.name == name) return file.Payload(take, bytes) && ParseAnimationClipPayload(bytes, outClip);
    }
    return false;
}

bool LoadAllModelAnimations(const std::filesystem::path& model, std::vector<AnimationClipAsset>& outClips,
                            std::uint64_t* outStamp) {
    outClips.clear();
    if (outStamp != nullptr) *outStamp = 0U;
    ModelInput file(model);
    std::vector<Take> takes;
    std::uint64_t stamp = 0;
    if (!file.Index(takes, stamp)) return false;
    if (outStamp != nullptr) *outStamp = stamp;
    outClips.reserve(takes.size());
    std::vector<std::byte> bytes;
    for (const Take& take : takes) {
        AnimationClipAsset clip;
        if (file.Payload(take, bytes) && ParseAnimationClipPayload(bytes, clip)) {
            clip.clipId = take.name;
            outClips.push_back(std::move(clip));
        }
    }
    return true;
}

AnimationClipSummary InspectModelAnimationSummary(const std::filesystem::path& model, const std::string& name) {
    ModelInput file(model);
    std::vector<Take> takes;
    std::uint64_t stamp = 0;
    if (!file.Index(takes, stamp)) return {};
    std::vector<std::byte> bytes;
    for (const Take& take : takes) {
        if (take.name == name) return file.Payload(take, bytes) ? InspectAnimationClipSummary(bytes) : AnimationClipSummary{};
    }
    return {};
}

bool InspectModelAnimationsSummary(const std::filesystem::path& model,
    std::vector<std::pair<std::string, AnimationClipSummary>>& outSummaries) {
    outSummaries.clear();
    ModelInput file(model);
    std::vector<Take> takes;
    std::uint64_t stamp = 0;
    if (!file.Index(takes, stamp)) return false;
    outSummaries.reserve(takes.size());
    std::vector<std::byte> bytes;
    for (const Take& take : takes) {
        outSummaries.emplace_back(take.name, file.Payload(take, bytes) ? InspectAnimationClipSummary(bytes) : AnimationClipSummary{});
    }
    return true;
}

std::vector<std::byte> ExtractModelAnimationSection(const std::vector<std::byte>& meshPayload) {
    const std::optional<std::size_t> start = SectionStart(meshPayload);
    if (!start.has_value()) {
        return {};
    }
    return std::vector<std::byte>(meshPayload.begin() + static_cast<std::ptrdiff_t>(*start), meshPayload.end());
}

std::uint64_t ReadModelAnimationStamp(const std::filesystem::path& model) {
    ModelInput file(model);
    std::vector<Take> takes;
    std::uint64_t stamp = 0;
    if (!file.Index(takes, stamp) || takes.empty()) return 0U;
    return stamp;
}

bool SaveModelAnimations(const std::filesystem::path& model, const std::vector<AnimationClipAsset>& clips, const std::uint64_t sourceStamp) {
    std::optional<std::vector<std::byte>> payload = ReadMeshPayload(model);
    if (!payload.has_value()) {
        return false;
    }
    if (const std::optional<std::size_t> start = SectionStart(*payload)) {
        payload->resize(*start);
    }
    if (!clips.empty()) {
        const std::size_t sectionAt = payload->size();
        Append(*payload, kModelAnimationSectionTag);
        Append(*payload, kVersion);
        Append(*payload, static_cast<std::uint32_t>(clips.size()));
        Append(*payload, sourceStamp);
        for (const AnimationClipAsset& clip : clips) {
            std::vector<std::byte> bytes;
            if (!SerializeAnimationClipPayload(clip, bytes)) {
                return false;
            }
            Append(*payload, static_cast<std::uint32_t>(clip.clipId.size()));
            const auto* name = reinterpret_cast<const std::byte*>(clip.clipId.data());
            payload->insert(payload->end(), name, name + clip.clipId.size());
            Append(*payload, clip.durationSeconds);
            Append(*payload, static_cast<std::uint32_t>(bytes.size()));
            payload->insert(payload->end(), bytes.begin(), bytes.end());
        }
        Append(*payload, static_cast<std::uint64_t>(sectionAt));
        Append(*payload, kModelAnimationSectionTag);
    }
    return WriteAeFile(model, AssetKind::Mesh, *payload);
}

bool SplitEmbeddedClipPath(const std::filesystem::path& path, std::filesystem::path& outModel, std::string& outTake) {
    const std::u8string u8 = path.generic_u8string();
    const std::string text(reinterpret_cast<const char*>(u8.data()), u8.size());
    const std::size_t hash = text.rfind('#');
    if (hash == std::string::npos || hash + 1U >= text.size()) {
        return false;
    }
    const std::string file = text.substr(0U, hash);
    constexpr std::string_view kModelExtension = ".asset";
    if (file.size() <= kModelExtension.size() || !file.ends_with(kModelExtension)) {
        return false;
    }
    outModel = std::filesystem::path{std::u8string_view{reinterpret_cast<const char8_t*>(file.data()), file.size()}};
    outTake = text.substr(hash + 1U);
    return true;
}

std::string AssetDisplayName(const std::filesystem::path& path) {
    const auto utf8Of = [](const std::filesystem::path& p) {
        const std::u8string u8 = p.u8string();
        return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
    };
    std::filesystem::path model;
    std::string take;
    if (!SplitEmbeddedClipPath(path, model, take)) {
        return utf8Of(path.stem());
    }
    // "Hero.fbx.asset" reads as "Hero".
    std::filesystem::path owner = model.stem();
    while (owner.has_extension()) {
        owner = owner.stem();
    }
    const std::string name = utf8Of(owner);
    return take.empty() || take == name ? name : name + " / " + take;
}

std::filesystem::path MakeEmbeddedClipPath(const std::filesystem::path& model, const std::string& take) {
    const std::u8string u8 = model.generic_u8string();
    std::string combined(reinterpret_cast<const char*>(u8.data()), u8.size());
    combined.push_back('#');
    combined += take;
    return std::filesystem::path{std::u8string_view{reinterpret_cast<const char8_t*>(combined.data()), combined.size()}};
}

} // namespace AE::Asset
