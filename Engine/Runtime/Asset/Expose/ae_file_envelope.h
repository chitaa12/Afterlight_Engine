// Copyright (c) 2026 Westward Studio. All Rights Reserved.


#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <iosfwd>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

namespace AE::Asset {

/// The `assetType` field of the native asset envelope below — one global numbering
/// shared by every native asset file on disk, so no two asset kinds can ever collide on the same
/// value. `Scene`/`Prefab` are consumed by `Scene::SceneSerializer`; `Blob` is the reference
/// "raw bytes" asset kind `AssetManager`'s tests/demonstration loader uses; `Bundle` is
/// `AssetBundle`'s packed-multi-asset format (a variable-length name-indexed entry table);
/// `Mesh`/`Texture`/`Shader`/`Material` are `MeshAsset`/`TextureAsset`/`ShaderAsset`/
/// `MaterialAsset`'s native asset formats (Part 7.2's rendering-facing asset types); `Save`
/// is `Save::SaveGameSystem`'s `.aesave` format (Part 17) — a *fixed* two-section payload
/// (a length-prefixed metadata JSON section, then a length-prefixed embedded world-state JSON
/// section), deliberately distinct in shape from `Bundle`'s variable-length entry table, since a
/// save file always has exactly these two sections, never a variable named set. `DataTable` is the
/// envelope-backed typed data-table asset format. `Audio` is the bounded
/// interleaved PCM16-derived normalized sample envelope used by typed `.asset` audio output. `Animation`
/// is the bounded JSON transform-sample/event envelope used by `.acast` importer output.
/// `AnimationLibrary` is the bounded JSON clip-reference envelope stored as a typed `.asset`.
/// `Font` is the bounded raw-sfnt-bytes envelope used by typed `.asset` font output. The
/// `assetType` value is never reused.
inline constexpr std::size_t kMaximumAeFilePayloadBytes = 512U * 1024U * 1024U;

/// Fixed byte size of the header EncodeAeFileEnvelope() writes: the four magic bytes, then a
/// little-endian `uint32` version, `uint32` assetType, `uint32` compressionMethod and `uint64`
/// payloadLength. Exposed so a reader that streams a payload from disk can seek straight to it
/// instead of loading the whole file - the on-disk layout still lives in exactly one place.
inline constexpr std::size_t kAeFileEnvelopeHeaderBytes =
    4U + sizeof(std::uint32_t) + sizeof(std::uint32_t) + sizeof(std::uint32_t) + sizeof(std::uint64_t);

enum class AssetKind : std::uint32_t {
    Scene = 1,
    Prefab = 2,
    Blob = 3,
    Bundle = 4,
    Mesh = 5,
    Texture = 6,
    Shader = 7,
    Material = 8,
    Save = 9,
    DataTable = 10,
    Audio = 11,
    Animation = 12,
    Skeleton = 13,
    AnimationLibrary = 14,
    Font = 15,
    MotionMontage = 16,
    /// A named list of montages stored in `.acast` that MontageSequencers can link to.
    MontageLibrary = 17,
    /// `.acpp`: a C++-implemented Blueprint graph.
    Blueprint = 18,
    /// A Particle System asset stored in `.asset`, defining emitters, module graphs, curves and renderers.
    ParticleSystem = 19,
    /// `.asset`: a Pose Database definition (the animation library it is built from, its schema and per-clip rules).
    PoseDatabase = 20,
    /// `.asset`: a Pose Router, the table that says which pose database a character searches from its state.
    PoseRouter = 21,
    /// `.asset`: a Traversal Rule set, the table that says which obstacle shapes a vault, a mantle or a climb fits.
    PoseTraversal = 22,
    /// `.asset`: an Environment Profile, the distances a character's probes look with and a test scene to try them on.
    PoseEnvironment = 23,
    /// `.asset`: an Interaction Set, what two characters do together: the roles, the clip and anchor of each, the contacts and when it can start.
    PoseInteraction = 24,
    /// `.asset`: a Takedown Set, what one character does to another that cannot answer: rows chosen by where the two stand, each a pair of clips, an anchor and what happens at an end.
    PoseTakedown = 25,
    /// `.asset`: a reusable PoseDrive feature schema shared by pose databases.
    PoseSchema = 26,
};

/// The fixed-size portion of a native asset file's header, returned by ReadAeFile() alongside the
/// payload bytes so callers can inspect `assetType`/`version` without re-parsing the file.
struct AeFileHeader {
    std::uint32_t version = 0;
    AssetKind assetType = AssetKind::Blob;
    std::uint32_t compressionMethod = 0;
};

/// Returns whether a payload can be represented by the bounded native asset envelope contract.
[[nodiscard]] bool IsAeFilePayloadSizeValid(std::size_t payloadBytes) noexcept;

/// Encodes `payload` as a native asset envelope in memory: magic "AE\0\0",
/// `version uint32` (the current payload schema version), `assetType uint32`,
/// `compressionMethod uint32` (always `0 = None`), `payloadLength uint64`, then `payload`
/// verbatim. All header integers are little-endian. It is the authoritative byte layout used by
/// both filesystem persistence and in-memory scene-history snapshots.
[[nodiscard]] std::vector<std::byte> EncodeAeFileEnvelope(AssetKind assetType,
                                                               const std::vector<std::byte>& payload);

/// Validates and decodes a universal `.ae*` binary envelope held in memory. `sourceDescription`
/// appears in diagnostic logging and should identify the caller's logical source. Returns
/// std::nullopt for bad magic, a truncated header/payload, unsupported version/compression, an invalid
/// asset-kind value, or an oversized payload. Trailing bytes remain permitted for compatibility with
/// ReadAeFile().
[[nodiscard]] std::optional<std::pair<AeFileHeader, std::vector<std::byte>>>
DecodeAeFileEnvelope(const std::vector<std::byte>& envelope,
                         std::string_view sourceDescription = "<memory>");

/// Writes `payload` to `path` using EncodeAeFileEnvelope(). The payload's own interpretation
/// (UTF-8 JSON text for Scene/Prefab, a binary directory+blob table for Bundle, raw file bytes for
/// Blob) is entirely up to the caller. Returns false (logging the path + reason) if the file can't
/// be opened or written.
[[nodiscard]] bool WriteAeFile(const std::filesystem::path& path, AssetKind assetType,
                                    const std::vector<std::byte>& payload);

/// Reads and validates a `.ae*` file written by WriteAeFile(), delegating binary parsing
/// to DecodeAeFileEnvelope(). Returns `std::nullopt` (logging a detailed `AE_ERROR`: path +
/// reason) on any failure — missing file, bad magic, truncated header/payload, invalid asset-kind
/// value, or an unsupported compression method — never throws and never crashes. It does not validate
/// `assetType` against any specific expected value; callers that care (e.g. `SceneSerializer` rejecting
/// a Bundle file, or vice versa) check `AeFileHeader::assetType` themselves.
/// Reads and validates only the fixed envelope header; does not load the asset payload.
[[nodiscard]] std::optional<AeFileHeader> ReadAeFileHeader(const std::filesystem::path& path);

/// Inspect an opened binary, seekable stream from its start. On success leaves it at the first
/// payload byte and returns the validated declared byte count, without allocating the payload.
[[nodiscard]] std::optional<AeFileHeader> ReadAeFileHeader(std::istream& stream, std::uint64_t& payloadBytes);

[[nodiscard]] std::optional<std::pair<AeFileHeader, std::vector<std::byte>>>
ReadAeFile(const std::filesystem::path& path);

} // namespace AE::Asset
