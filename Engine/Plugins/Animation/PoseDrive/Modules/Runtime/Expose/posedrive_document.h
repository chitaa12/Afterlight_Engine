// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include "posedrive_api.h"
#include "posedrive_schema.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace AE::PoseDrive {

// Forward declaration: schema document APIs return this before its full definition below.
struct DocumentResult;

// The Pose Database as the editor edits it, with no user interface in it: the open `.asset`, its schema, the clips of
// its animation library with the rule each has, an undo history, and building the search database from them. The editor
// window shows and drives this; tests drive it directly.

/// The asset kinds of the files the document reads and writes (the engine's `.ae*` envelope kinds, ae_assets.h).
inline constexpr std::uint32_t kAnimationLibraryKind = 14U;
inline constexpr std::uint32_t kPoseDatabaseKind = 20U;

/// Paths cross the plugin boundary as UTF-8 text.
[[nodiscard]] inline std::filesystem::path PathFromUtf8(const std::string& text) {
    return std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(text.data()), text.size()));
}
[[nodiscard]] inline std::string PathToUtf8(const std::filesystem::path& path) {
    const std::u8string text = path.generic_u8string();
    return std::string(reinterpret_cast<const char*>(text.data()), text.size());
}

/// An asset's id: the 64-bit guid the engine's asset registry knows it by (0 is none).
using AssetId = std::uint64_t;

/// Lightweight clip metadata supplied by the host asset system.
struct ClipFileSummary final {
    bool valid = false;
    bool conformed = false;
    bool hasRest = false;
    bool hasBones = false;
    double durationSeconds = 0.0;
    std::size_t objectSampleCount = 0U;
    std::size_t eventCount = 0U;
    std::size_t boneTrackCount = 0U;
    std::size_t objectTrackCount = 0U;
    std::size_t restBoneCount = 0U;
    std::size_t morphTrackCount = 0U;
};

/// Where the document finds and keeps things. The editor plugin fills it from the engine's services; a test fills it
/// with files of its own. Every member is needed except `resolve` and `loadClip` for a document that is never built.
struct DocumentIo final {
    /// The payload of the `.ae*` file at `path` when it is of `kind`, or nothing.
    std::function<std::optional<std::string>(const std::string& path, std::uint32_t kind)> read;
    /// Writes `payload` as a `.ae*` file of `kind` at `path`.
    std::function<bool(const std::string& path, std::uint32_t kind, const std::string& payload)> write;
    /// An asset's file from its id (empty when unknown).
    std::function<std::string(AssetId)> resolve;
    /// A clip file as PoseDrive's runtime sees a clip (null when it cannot be read).
    std::function<std::shared_ptr<const PoseClip>(const std::string& path)> loadClip;
    /// Host-side metadata inspection; Runtime does not depend on engine asset internals.
    std::function<bool(const std::string& path, ClipFileSummary& out)> inspectClip;
};

/// A new, valid `.asset` at `path`: the id taken from the file name, the starter schema, no library yet.
[[nodiscard]] bool CreateStarterPoseDatabase(const DocumentIo& io, const std::filesystem::path& path);

/// The reusable schema asset kind. Asset kind numbers are global and never reused.
inline constexpr std::uint32_t kPoseSchemaKind = 26U;
inline constexpr std::string_view kPoseSchemaExtension = ".asset";

/// A standalone, reusable Pose Schema document. It owns validation, persistence and undo independently
/// of any Pose Database; databases can reference the same schema asset.
[[nodiscard]] bool CreateStarterPoseSchema(const DocumentIo& io, const std::filesystem::path& path);
[[nodiscard]] std::string SerializePoseSchemaAsset(const PoseSchema& schema);
[[nodiscard]] bool ParsePoseSchemaAsset(const std::string& payload, PoseSchema& out);

class PoseSchemaDocument final {
public:
    explicit PoseSchemaDocument(DocumentIo io);
    [[nodiscard]] DocumentResult Open(const std::filesystem::path& path);
    [[nodiscard]] DocumentResult Save();
    [[nodiscard]] bool IsOpen() const noexcept { return m_open; }
    [[nodiscard]] bool IsDirty() const noexcept { return m_open && m_schema != m_saved; }
    [[nodiscard]] const std::filesystem::path& Path() const noexcept { return m_path; }
    [[nodiscard]] const PoseSchema& Schema() const noexcept { return m_schema; }
    [[nodiscard]] const SchemaResult& Validation() const noexcept { return m_validation; }
    void Edit(const std::function<void(PoseSchema&)>& edit);
    /// Add (-1) or replace an authored channel; keep local group links intact across an ID change.
    [[nodiscard]] DocumentResult SetChannel(int row, const FeatureChannel& channel);
    [[nodiscard]] bool CanUndo() const noexcept { return !m_undo.empty(); }
    [[nodiscard]] bool CanRedo() const noexcept { return !m_redo.empty(); }
    bool Undo();
    bool Redo();

private:
    void Revalidate();
    void Remember();
    DocumentIo m_io;
    bool m_open = false;
    std::filesystem::path m_path;
    PoseSchema m_schema;
    PoseSchema m_saved;
    SchemaResult m_validation;
    std::vector<PoseSchema> m_undo;
    std::vector<PoseSchema> m_redo;
    static constexpr std::size_t kMaximumUndo = 200U;
};

/// What a Pose Database stores (the engine's `.asset` payload, "ae-pose-database-v1").
inline constexpr std::size_t kMaximumRuleRequirements = 16U;

struct ClipRule final {
    AssetId clip = 0U;
    bool enabled = true;
    bool looping = false;
    std::vector<std::string> tags;
    /// What must hold around the character for the clip to be played ("env.wallDistance=0.2..1.0"; see
    /// ParseRequirement): the clip's capability. Empty: it can be played anywhere.
    std::vector<std::string> requirements;
    /// Also build a left/right mirrored copy, and copies played at these speeds (see `TimeWarpsProblem`).
    bool mirrored = false;
    std::vector<float> timeWarps;
    [[nodiscard]] bool operator==(const ClipRule&) const noexcept = default;
};

/// A movement category the database offers (see ParseMovementCategory for the text).
struct CategoryRule final {
    std::string id;
    std::string text;
    [[nodiscard]] bool operator==(const CategoryRule&) const noexcept = default;
};

struct PoseDatabaseFile final {
    std::string databaseId;
    AssetId animationLibrary = 0U;
    std::string schemaJson; // Legacy embedded schema; empty when schemaAsset is set.
    AssetId schemaAsset = 0U;
    std::vector<ClipRule> clipRules;
    std::vector<CategoryRule> categories;
    std::string quantization = "float32";
    std::string index = "auto";
    /// The plane mirrored copies are reflected in ("x" or "z") and the joints that are each other's left and right.
    std::string mirrorAxis = "x";
    std::vector<std::pair<std::string, std::string>> mirrorPairs;
    [[nodiscard]] bool operator==(const PoseDatabaseFile&) const noexcept = default;
};

/// Why `warps` cannot be the speeds of a clip's copies (empty: they can): at most 4, each from 0.25 to 4, none 1, none
/// twice.
[[nodiscard]] std::string TimeWarpsProblem(const std::vector<float>& warps);
/// Why the pairs cannot be a mirror table (empty: they can): a name empty, a joint with itself, a joint in two pairs, or
/// too many. `axis` is "x" or "z".
[[nodiscard]] std::string MirrorProblem(const std::string& axis, const std::vector<std::pair<std::string, std::string>>& pairs);

/// Whether the file's content is storable (the same rules the engine checks when it cooks the asset).
[[nodiscard]] bool IsPoseDatabaseFileValid(const PoseDatabaseFile& file) noexcept;
[[nodiscard]] std::string SerializePoseDatabaseFile(const PoseDatabaseFile& file);
[[nodiscard]] bool ParsePoseDatabaseFile(const std::string& payload, PoseDatabaseFile& out);

/// The id a clip has in a built database: "<name>@<guid>". The engine plays clips by asset guid, so a database built by
/// the editor says which asset each of its clips is in the clip's id, and the runtime reads it back from there.
[[nodiscard]] std::string MakeBuiltClipId(const std::string& name, AssetId clip);
/// The guid in an id made by `MakeBuiltClipId`, or nothing (an id from another source).
[[nodiscard]] std::optional<AssetId> ParseBuiltClipId(const std::string& id);

/// One clip of the animation library as the database sees it.
struct DocumentClip final {
    AssetId clip = 0U;
    std::string name;
    bool enabled = true;
    bool looping = false;
    std::vector<std::string> tags;
    std::vector<std::string> requirements;
    bool mirrored = false;
    std::vector<float> timeWarps;
    /// Lightweight metadata from the clip envelope; no keyframe curves are retained.
    bool metadataValid = false;
    bool conformed = false;
    bool hasRest = false;
    bool hasBones = false;
    double durationSeconds = 0.0;
    std::size_t objectSampleCount = 0U;
    std::size_t eventCount = 0U;
    std::size_t boneTrackCount = 0U;
    std::size_t objectTrackCount = 0U;
    std::size_t restBoneCount = 0U;
    std::size_t morphTrackCount = 0U;
    /// The clip's file could not be found.
    bool missing = false;
};

enum class DocumentCode : std::uint8_t {
    Ok = 0,
    CannotRead,
    NoLibrary,
    LibraryUnreadable,
    NoClips,
    ClipUnreadable,
    InvalidSchema,
    UnknownTag,
    CannotWrite,
    NoMirrorPairs,
};

struct DocumentResult final {
    DocumentCode code = DocumentCode::Ok;
    std::string message;
    [[nodiscard]] bool IsOk() const noexcept {
        return code == DocumentCode::Ok;
    }
};

class PoseDatabaseDocument final {
public:
    explicit PoseDatabaseDocument(DocumentIo io);

    [[nodiscard]] DocumentResult Open(const std::filesystem::path& path);
    [[nodiscard]] DocumentResult Save();
    [[nodiscard]] bool IsOpen() const noexcept {
        return m_open;
    }
    [[nodiscard]] bool IsDirty() const noexcept {
        return m_open && m_asset != m_saved;
    }
    [[nodiscard]] const std::filesystem::path& Path() const noexcept {
        return m_path;
    }
    /// Where the built search database is written: beside the asset, `<name>.pddb`.
    [[nodiscard]] std::filesystem::path OutputPath() const;

    [[nodiscard]] const std::string& Id() const noexcept {
        return m_asset.databaseId;
    }
    [[nodiscard]] AssetId AnimationLibrary() const noexcept {
        return m_asset.animationLibrary;
    }
    [[nodiscard]] AssetId SchemaAsset() const noexcept {
        return m_asset.schemaAsset;
    }
    /// Links a validated standalone .aesc asset.
    [[nodiscard]] DocumentResult SetSchemaAsset(AssetId guid, const std::filesystem::path& schemaPath);
    [[nodiscard]] const PoseSchema& Schema() const noexcept {
        return m_schema;
    }
    /// Why the schema cannot be built from, or empty when it can.
    [[nodiscard]] const std::string& SchemaProblem() const noexcept {
        return m_schemaProblem;
    }
    [[nodiscard]] const std::string& Quantization() const noexcept {
        return m_asset.quantization;
    }
    [[nodiscard]] const std::string& Index() const noexcept {
        return m_asset.index;
    }
    /// The library's clips with their rules, in library order. Empty until a library is set.
    [[nodiscard]] const std::vector<DocumentClip>& Clips() const noexcept {
        return m_clips;
    }
    [[nodiscard]] std::size_t EnabledClipCount() const noexcept;
    /// How many clips a build makes of the enabled ones: each clip, its time-warped copies and its mirrored copy (which
    /// has the same warped copies).
    [[nodiscard]] std::size_t BuiltClipCount() const noexcept;
    [[nodiscard]] const std::string& MirrorAxis() const noexcept {
        return m_asset.mirrorAxis;
    }
    [[nodiscard]] const std::vector<std::pair<std::string, std::string>>& MirrorPairs() const noexcept {
        return m_asset.mirrorPairs;
    }

    // Edits. Each one is a single undo step, makes the document dirty, and returns false (changing nothing) when it
    // refers to something that is not there or would store something invalid.
    /// Takes the clips from the library asset at `libraryPath` (`guid` is its asset id).
    [[nodiscard]] DocumentResult SetAnimationLibrary(AssetId guid, const std::filesystem::path& libraryPath);
    void ClearAnimationLibrary();
    [[nodiscard]] bool SetClipEnabled(AssetId clip, bool enabled);
    [[nodiscard]] bool SetClipLooping(AssetId clip, bool looping);
    [[nodiscard]] bool SetClipTags(AssetId clip, std::vector<std::string> tags);
    /// Applies only explicit additions/removals to the given clips; mixed tags are preserved.
    /// Validates every ID and tag before changing anything. One dialog = one undo step.
    [[nodiscard]] bool UpdateClipTags(const std::vector<AssetId>& clips, const std::vector<std::string>& add,
                                      const std::vector<std::string>& remove);
    /// Also build a mirrored copy of the clip. False for an unknown clip.
    [[nodiscard]] bool SetClipMirrored(AssetId clip, bool mirrored);
    /// Also build copies played at these speeds (an empty list: none). False for an unknown clip or speeds that
    /// `TimeWarpsProblem` refuses.
    [[nodiscard]] bool SetClipTimeWarps(AssetId clip, std::vector<float> warps);
    /// The mirror plane and joint pairs (one undo step). The reason it was refused (nothing changes), or empty.
    [[nodiscard]] std::string SetMirror(const std::string& axis, std::vector<std::pair<std::string, std::string>> pairs);
    /// Sets what must hold for a clip to be played. False for an unknown clip or a requirement that cannot be read.
    [[nodiscard]] bool SetClipRequirements(AssetId clip, std::vector<std::string> requirements);
    [[nodiscard]] bool SetAllClipsEnabled(bool enabled);
    /// The movement categories the database offers a Pose Search node.
    [[nodiscard]] const std::vector<CategoryRule>& Categories() const noexcept {
        return m_asset.categories;
    }
    /// Replaces the categories (one undo step). False, changing nothing, for an id twice or text that cannot be read.
    [[nodiscard]] bool SetCategories(std::vector<CategoryRule> categories);
    /// What is wrong with a category beyond its text: a tag the schema does not have. Empty when nothing is.
    [[nodiscard]] std::string CategoryProblem(const std::string& id) const;
    [[nodiscard]] bool SetQuantization(const std::string& quantization);
    [[nodiscard]] bool SetIndex(const std::string& index);
    /// Changes the schema through `edit`. The change is kept even when the result does not validate (a schema is edited
    /// in steps); `SchemaProblem()` then says why it cannot be built from. A tag removed from the schema is also taken
    /// off every clip.
    void EditSchema(const std::function<void(PoseSchema&)>& edit);

    [[nodiscard]] bool CanUndo() const noexcept {
        return !m_undo.empty();
    }
    [[nodiscard]] bool CanRedo() const noexcept {
        return !m_redo.empty();
    }
    bool Undo();
    bool Redo();

    /// Reads the enabled clips' files and gathers what a build needs; its output is `OutputPath()`.
    [[nodiscard]] DocumentResult PrepareBuild(Api::BuildRequest& outRequest) const;

private:
    struct Snapshot final {
        PoseDatabaseFile asset;
        PoseSchema schema;
        std::vector<DocumentClip> clips;
    };
    [[nodiscard]] Snapshot Capture() const;
    void Restore(Snapshot snapshot);
    void Remember();
    void Revalidate();
    /// Rewrites the rules in `m_asset` from `m_clips` (only the clips that differ from the default are kept).
    void StoreRules();
    [[nodiscard]] DocumentClip* Find(AssetId clip);

    DocumentIo m_io;
    bool m_open = false;
    std::filesystem::path m_path;
    PoseDatabaseFile m_asset;
    PoseDatabaseFile m_saved;
    PoseSchema m_schema;
    std::string m_schemaProblem;
    std::vector<DocumentClip> m_clips;
    std::vector<Snapshot> m_undo;
    std::vector<Snapshot> m_redo;
    static constexpr std::size_t kMaximumUndo = 200U;
};

} // namespace AE::PoseDrive
