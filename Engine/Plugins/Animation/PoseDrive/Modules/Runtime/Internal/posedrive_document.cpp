// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "posedrive_document.h"


#include "posedrive_clip_names.h"
#include "posedrive_mirror_table.h"
#include "posedrive_movement.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <exception>
#include <limits>
#include <string_view>
#include <system_error>
#include <unordered_set>
#include <utility>

namespace AE::PoseDrive {

namespace {

[[nodiscard]] DocumentResult Fail(const DocumentCode code, std::string message) {
    DocumentResult result;
    result.code = code;
    result.message = std::move(message);
    return result;
}

[[nodiscard]] std::string Utf8(const std::filesystem::path& path) {
    return PathToUtf8(path);
}

/// A clip under the id it has in a built database.
class BuiltClip final : public PoseClip {
public:
    BuiltClip(std::shared_ptr<const PoseClip> source, std::string id) : m_source(std::move(source)), m_id(std::move(id)) {}
    [[nodiscard]] const std::string& Id() const noexcept override {
        return m_id;
    }
    [[nodiscard]] double Duration() const noexcept override {
        return m_source->Duration();
    }
    [[nodiscard]] bool Skeletal() const noexcept override {
        return m_source->Skeletal();
    }
    [[nodiscard]] bool Conformed() const noexcept override {
        return m_source->Conformed();
    }
    [[nodiscard]] const std::vector<ClipBone>& Bones() const noexcept override {
        return m_source->Bones();
    }
    [[nodiscard]] bool SampleLocal(const double timeSeconds, const bool looping, std::vector<LocalTransform>& out) const override {
        return m_source->SampleLocal(timeSeconds, looping, out);
    }
    [[nodiscard]] const std::vector<ClipMarker>& Markers() const noexcept override {
        return m_source->Markers();
    }
    [[nodiscard]] const std::vector<ClipCurve>& Curves() const noexcept override {
        return m_source->Curves();
    }

private:
    std::shared_ptr<const PoseClip> m_source;
    std::string m_id;
};

[[nodiscard]] bool IsDefaultRule(const DocumentClip& clip) noexcept {
    return clip.enabled && !clip.looping && clip.tags.empty() && clip.requirements.empty() && !clip.mirrored && clip.timeWarps.empty();
}

} // namespace

namespace {

using Json = nlohmann::json;
constexpr std::string_view kPoseDatabaseSchemaName = "ae-pose-database-v1";
constexpr std::size_t kMaximumRules = 8192U;
constexpr std::size_t kMaximumIdentifierBytes = 128U;
constexpr std::size_t kMaximumSchemaBytes = 256U * 1024U;
constexpr std::size_t kMaximumRuleTags = 32U;
constexpr std::size_t kMaximumCategories = 64U;
constexpr std::size_t kMaximumCategoryBytes = 1024U;
constexpr std::size_t kMaximumPayloadBytes = 16U * 1024U * 1024U;
constexpr std::array<std::string_view, 3> kQuantizations{"float32", "float16", "uint8"};
constexpr std::array<std::string_view, 4> kIndexes{"auto", "linear", "kd", "vp"};
constexpr std::array<std::string_view, 2> kMirrorAxes{"x", "z"};
constexpr std::size_t kMaximumMirrorPairs = 256U;

[[nodiscard]] bool GoodName(const std::string& name) noexcept {
    return !name.empty() && name.size() <= kMaximumIdentifierBytes && name.find('\0') == std::string::npos;
}

template <std::size_t N>
[[nodiscard]] bool OneOf(const std::string_view value, const std::array<std::string_view, N>& allowed) noexcept {
    return std::ranges::find(allowed, value) != allowed.end();
}

} // namespace

std::string TimeWarpsProblem(const std::vector<float>& warps) {
    if (warps.size() > 4U) {
        return "a clip has at most 4 time-warped copies";
    }
    for (std::size_t i = 0U; i < warps.size(); ++i) {
        if (!std::isfinite(warps[i]) || warps[i] < kMinimumTimeWarp || warps[i] > kMaximumTimeWarp) {
            return "a speed must be from 0.25 to 4";
        }
        if (warps[i] == 1.0F) {
            return "a speed of 1 is the clip itself";
        }
        if (std::ranges::find(warps.begin(), warps.begin() + static_cast<std::ptrdiff_t>(i), warps[i]) != warps.begin() + static_cast<std::ptrdiff_t>(i)) {
            return "a speed is given twice";
        }
    }
    return {};
}

std::string MirrorProblem(const std::string& axis, const std::vector<std::pair<std::string, std::string>>& pairs) {
    if (!OneOf(axis, kMirrorAxes)) {
        return "the mirror plane is x or z";
    }
    if (pairs.size() > kMaximumMirrorPairs) {
        return "at most " + std::to_string(kMaximumMirrorPairs) + " joint pairs";
    }
    MirrorTable table;
    for (const auto& [left, right] : pairs) {
        if (!GoodName(left) || !GoodName(right)) {
            return "a joint name is empty or too long";
        }
        table.pairs.push_back(MirrorPair{left, right});
    }
    std::string problem;
    static_cast<void>(ValidateMirrorTable(table, problem));
    return problem;
}

bool IsPoseDatabaseFileValid(const PoseDatabaseFile& file) noexcept {
    if (!GoodName(file.databaseId) || (file.schemaAsset != 0U && !file.schemaJson.empty()) || file.schemaJson.size() > kMaximumSchemaBytes ||
        file.schemaJson.find('\0') != std::string::npos || file.clipRules.size() > kMaximumRules ||
        !OneOf(file.quantization, kQuantizations) || !OneOf(file.index, kIndexes)) {
        return false;
    }
    if (file.categories.size() > kMaximumCategories || !MirrorProblem(file.mirrorAxis, file.mirrorPairs).empty()) {
        return false;
    }
    std::unordered_set<std::string> categoryIds;
    for (const CategoryRule& category : file.categories) {
        if (!GoodName(category.id) || category.text.size() > kMaximumCategoryBytes || !categoryIds.insert(category.id).second ||
            !ParseMovementCategory(category.id, category.text).problem.empty()) {
            return false;
        }
    }
    std::unordered_set<AssetId> seen;
    for (const ClipRule& rule : file.clipRules) {
        if (rule.clip == 0U || !seen.insert(rule.clip).second || rule.tags.size() > kMaximumRuleTags) {
            return false;
        }
        for (const std::string& tag : rule.tags) {
            if (!GoodName(tag)) {
                return false;
            }
        }
        if (rule.requirements.size() > kMaximumRuleRequirements || !TimeWarpsProblem(rule.timeWarps).empty()) {
            return false;
        }
        for (const std::string& requirement : rule.requirements) {
            if (!ParseRequirement(requirement).problem.empty()) {
                return false;
            }
        }
    }
    return true;
}

std::string SerializePoseDatabaseFile(const PoseDatabaseFile& file) {
    Json document{{"schema", kPoseDatabaseSchemaName},
                  {"databaseId", file.databaseId},
                  {"animationLibrary", file.animationLibrary},
                  {"schemaJson", file.schemaJson},
                  {"quantization", file.quantization},
                  {"index", file.index},
                  {"clipRules", Json::array()}};
    if (file.schemaAsset != 0U) {
        document["schemaAsset"] = file.schemaAsset;
    }
    for (const ClipRule& rule : file.clipRules) {
        document["clipRules"].push_back({{"clip", rule.clip}, {"enabled", rule.enabled}, {"looping", rule.looping}, {"tags", rule.tags}});
        if (!rule.requirements.empty()) {
            document["clipRules"].back()["requires"] = rule.requirements;
        }
        if (rule.mirrored) {
            document["clipRules"].back()["mirrored"] = true;
        }
        if (!rule.timeWarps.empty()) {
            document["clipRules"].back()["timeWarps"] = rule.timeWarps;
        }
    }
    if (!file.mirrorPairs.empty() || file.mirrorAxis != "x") {
        Json pairs = Json::array();
        for (const auto& [left, right] : file.mirrorPairs) {
            pairs.push_back(Json::array({left, right}));
        }
        document["mirror"] = {{"axis", file.mirrorAxis}, {"pairs", std::move(pairs)}};
    }
    if (!file.categories.empty()) {
        document["movement"] = Json::array();
        for (const CategoryRule& category : file.categories) {
            document["movement"].push_back({{"id", category.id}, {"text", category.text}});
        }
    }
    return document.dump();
}

bool ParsePoseDatabaseFile(const std::string& payload, PoseDatabaseFile& out) {
    if (payload.empty() || payload.size() > kMaximumPayloadBytes) {
        return false;
    }
    try {
        const Json document = Json::parse(payload);
        if (!document.is_object() || document.value("schema", std::string{}) != kPoseDatabaseSchemaName) {
            return false;
        }
        PoseDatabaseFile candidate;
        candidate.databaseId = document.at("databaseId").get<std::string>();
        candidate.animationLibrary = document.at("animationLibrary").get<std::uint64_t>();
        candidate.schemaJson = document.at("schemaJson").get<std::string>();
        candidate.schemaAsset = document.value("schemaAsset", AssetId{0U});
        candidate.quantization = document.at("quantization").get<std::string>();
        candidate.index = document.at("index").get<std::string>();
        const Json& rules = document.at("clipRules");
        if (!rules.is_array() || rules.size() > kMaximumRules) {
            return false;
        }
        for (const Json& value : rules) {
            ClipRule rule;
            rule.clip = value.at("clip").get<std::uint64_t>();
            rule.enabled = value.at("enabled").get<bool>();
            rule.looping = value.at("looping").get<bool>();
            rule.tags = value.at("tags").get<std::vector<std::string>>();
            if (value.contains("requires")) {
                rule.requirements = value.at("requires").get<std::vector<std::string>>();
            }
            rule.mirrored = value.value("mirrored", false);
            if (value.contains("timeWarps")) {
                rule.timeWarps = value.at("timeWarps").get<std::vector<float>>();
            }
            candidate.clipRules.push_back(std::move(rule));
        }
        if (document.contains("movement")) {
            const Json& movement = document.at("movement");
            if (!movement.is_array() || movement.size() > kMaximumCategories) {
                return false;
            }
            for (const Json& value : movement) {
                candidate.categories.push_back(CategoryRule{value.at("id").get<std::string>(), value.at("text").get<std::string>()});
            }
        }
        if (document.contains("mirror")) {
            const Json& mirror = document.at("mirror");
            candidate.mirrorAxis = mirror.at("axis").get<std::string>();
            const Json& pairs = mirror.at("pairs");
            if (!pairs.is_array() || pairs.size() > kMaximumMirrorPairs) {
                return false;
            }
            for (const Json& pair : pairs) {
                if (!pair.is_array() || pair.size() != 2U) {
                    return false;
                }
                candidate.mirrorPairs.emplace_back(pair[0].get<std::string>(), pair[1].get<std::string>());
            }
        }
        if (!IsPoseDatabaseFileValid(candidate)) {
            return false;
        }
        out = std::move(candidate);
        return true;
    } catch (const std::exception&) {
        return false;
    }
}

bool CreateStarterPoseDatabase(const DocumentIo& io, const std::filesystem::path& path) {
    PoseDatabaseFile file;
    file.databaseId = Utf8(path.stem());
    if (file.databaseId.empty() || !io.write) {
        return false;
    }
    file.schemaJson = SerializePoseSchema(Api::MakeStarterSchema());
    return IsPoseDatabaseFileValid(file) && io.write(Utf8(path), kPoseDatabaseKind, SerializePoseDatabaseFile(file));
}

PoseDatabaseDocument::PoseDatabaseDocument(DocumentIo io) : m_io(std::move(io)) {}

std::filesystem::path PoseDatabaseDocument::OutputPath() const {
    std::filesystem::path output = m_path;
    output.replace_extension(".pddb");
    return output;
}

std::size_t PoseDatabaseDocument::EnabledClipCount() const noexcept {
    return static_cast<std::size_t>(std::ranges::count_if(m_clips, [](const DocumentClip& c) { return c.enabled; }));
}

DocumentClip* PoseDatabaseDocument::Find(const AssetId clip) {
    const auto found = std::ranges::find_if(m_clips, [&](const DocumentClip& c) { return c.clip == clip; });
    return found == m_clips.end() ? nullptr : &*found;
}

void PoseDatabaseDocument::Revalidate() {
    m_schemaProblem.clear();
    if (const SchemaResult result = ValidatePoseSchema(m_schema); !result.IsValid()) {
        m_schemaProblem = result.field.empty() ? result.message : result.field + ": " + result.message;
    }
}

void PoseDatabaseDocument::StoreRules() {
    m_asset.clipRules.clear();
    for (const DocumentClip& clip : m_clips) {
        if (!IsDefaultRule(clip)) {
            m_asset.clipRules.push_back(ClipRule{clip.clip, clip.enabled, clip.looping, clip.tags, clip.requirements, clip.mirrored, clip.timeWarps});
        }
    }
}

PoseDatabaseDocument::Snapshot PoseDatabaseDocument::Capture() const {
    return Snapshot{m_asset, m_schema, m_clips};
}

void PoseDatabaseDocument::Restore(Snapshot snapshot) {
    m_asset = std::move(snapshot.asset);
    m_schema = std::move(snapshot.schema);
    m_clips = std::move(snapshot.clips);
    Revalidate();
}

void PoseDatabaseDocument::Remember() {
    m_undo.push_back(Capture());
    if (m_undo.size() > kMaximumUndo) {
        m_undo.erase(m_undo.begin());
    }
    m_redo.clear();
}

bool PoseDatabaseDocument::Undo() {
    if (m_undo.empty()) {
        return false;
    }
    m_redo.push_back(Capture());
    Restore(std::move(m_undo.back()));
    m_undo.pop_back();
    return true;
}

bool PoseDatabaseDocument::Redo() {
    if (m_redo.empty()) {
        return false;
    }
    m_undo.push_back(Capture());
    Restore(std::move(m_redo.back()));
    m_redo.pop_back();
    return true;
}

namespace {

[[nodiscard]] DocumentResult ReadClips(const AssetId libraryGuid, const std::filesystem::path& libraryPath, const DocumentIo& io,
                                       const PoseDatabaseFile& rules, std::vector<DocumentClip>& out) {
    std::vector<ClipName> entries;
    const std::optional<std::string> payload = libraryPath.empty() || !io.read ? std::nullopt : io.read(Utf8(libraryPath), kAnimationLibraryKind);
    if (!payload.has_value() || !ParseClipNames(*payload, entries)) {
        return Fail(DocumentCode::LibraryUnreadable, "The animation library " + std::to_string(libraryGuid) + " could not be read.");
    }
    out.clear();
    out.reserve(entries.size());
    for (const ClipName& entry : entries) {
        DocumentClip clip;
        clip.clip = entry.clip;
        clip.name = entry.name;
        if (const auto rule = std::ranges::find_if(rules.clipRules, [&](const ClipRule& r) { return r.clip == entry.clip; });
            rule != rules.clipRules.end()) {
            clip.enabled = rule->enabled;
            clip.looping = rule->looping;
            clip.tags = rule->tags;
            clip.requirements = rule->requirements;
            clip.mirrored = rule->mirrored;
            clip.timeWarps = rule->timeWarps;
        }
        std::error_code error;
        const std::string file = io.resolve ? io.resolve(entry.clip) : std::string{};
        const auto status = file.empty() ? std::filesystem::file_status{} : std::filesystem::status(PathFromUtf8(file), error);
        const bool regularFile = std::filesystem::is_regular_file(status);
        // A resolved model take is a virtual path; the host validates its model and take.
        const bool possiblyEmbedded = status.type() == std::filesystem::file_type::not_found && file.find('#') != std::string::npos;
        clip.missing = !regularFile;
        if (regularFile || possiblyEmbedded) {
            ClipFileSummary summary;
            if (io.inspectClip && io.inspectClip(file, summary)) {
                clip.metadataValid = summary.valid;
                clip.missing = !regularFile && !summary.valid;
                clip.conformed = summary.conformed;
                clip.hasRest = summary.hasRest;
                clip.hasBones = summary.hasBones;
                clip.durationSeconds = summary.durationSeconds;
                clip.objectSampleCount = summary.objectSampleCount;
                clip.eventCount = summary.eventCount;
                clip.boneTrackCount = summary.boneTrackCount;
                clip.objectTrackCount = summary.objectTrackCount;
                clip.restBoneCount = summary.restBoneCount;
                clip.morphTrackCount = summary.morphTrackCount;
            }
        }
        out.push_back(std::move(clip));
    }
    return {};
}

} // namespace

DocumentResult PoseDatabaseDocument::Open(const std::filesystem::path& path) {
    PoseDatabaseFile asset;
    const std::optional<std::string> payload = m_io.read ? m_io.read(Utf8(path), kPoseDatabaseKind) : std::nullopt;
    if (!payload.has_value() || !ParsePoseDatabaseFile(*payload, asset)) {
        return Fail(DocumentCode::CannotRead, Utf8(path.filename()) + " is not a readable Pose Database.");
    }
    PoseSchema schema;
    std::string problem;
    if (asset.schemaAsset != 0U) {
        const std::string schemaFile = m_io.resolve ? m_io.resolve(asset.schemaAsset) : std::string{};
        const std::optional<std::string> schemaPayload = schemaFile.empty() || !m_io.read ? std::nullopt : m_io.read(schemaFile, kPoseSchemaKind);
        if (!schemaPayload || !ParsePoseSchemaAsset(*schemaPayload, schema)) {
            schema = PoseSchema{};
            problem = "The referenced Pose Schema asset could not be read.";
        }
    } else if (asset.schemaJson.empty()) {
        schema = Api::MakeStarterSchema();
    } else if (const SchemaResult parsed = ParsePoseSchema(asset.schemaJson, schema); !parsed.IsValid()) {
        schema = PoseSchema{};
        problem = parsed.field.empty() ? parsed.message : parsed.field + ": " + parsed.message;
    }
    std::vector<DocumentClip> clips;
    DocumentResult libraryResult;
    if (asset.animationLibrary != 0U) {
        const std::filesystem::path libraryPath = m_io.resolve ? PathFromUtf8(m_io.resolve(asset.animationLibrary)) : std::filesystem::path{};
        libraryResult = ReadClips(asset.animationLibrary, libraryPath, m_io, asset, clips);
    }
    m_open = true;
    m_path = path;
    m_asset = asset;
    m_saved = asset;
    m_schema = std::move(schema);
    m_clips = std::move(clips);
    m_undo.clear();
    m_redo.clear();
    if (problem.empty()) {
        Revalidate();
    } else {
        m_schemaProblem = std::move(problem);
    }
    return libraryResult;   // an unreadable library is reported, the document is open all the same
}

DocumentResult PoseDatabaseDocument::Save() {
    if (!m_open) {
        return Fail(DocumentCode::CannotWrite, "There is no Pose Database open.");
    }
    if (!m_schemaProblem.empty()) {
        return Fail(DocumentCode::InvalidSchema, "The schema is not valid, so it is not saved: " + m_schemaProblem);
    }
    // The Database and Search windows may edit the same file on the UI thread. Never
    // replace another window's saved changes (or recreate a removed/unreadable file).
    const auto current = m_io.read ? m_io.read(Utf8(m_path), kPoseDatabaseKind) : std::nullopt;
    PoseDatabaseFile onDisk;
    if (!current || !ParsePoseDatabaseFile(*current, onDisk) || onDisk != m_saved) {
        return Fail(DocumentCode::CannotWrite, "The Pose Database changed on disk or is unreadable. "
                                               "Nothing was overwritten. Reopen it before editing again.");
    }
    if (!IsPoseDatabaseFileValid(m_asset) || !m_io.write || !m_io.write(Utf8(m_path), kPoseDatabaseKind, SerializePoseDatabaseFile(m_asset))) {
        return Fail(DocumentCode::CannotWrite, "Could not write " + Utf8(m_path.filename()) + ".");
    }
    m_saved = m_asset;
    return {};
}

DocumentResult PoseDatabaseDocument::SetSchemaAsset(const AssetId guid, const std::filesystem::path& schemaPath) {
    if (guid == 0U || schemaPath.empty() || !m_io.read) {
        return Fail(DocumentCode::CannotRead, "Choose a valid Pose Schema asset.");
    }
    const std::optional<std::string> payload = m_io.read(Utf8(schemaPath), kPoseSchemaKind);
    PoseSchema schema;
    if (!payload || !ParsePoseSchemaAsset(*payload, schema)) {
        return Fail(DocumentCode::InvalidSchema, "The selected Pose Schema asset is unreadable or invalid.");
    }
    if (m_asset.schemaAsset == guid && m_schema == schema) {
        return {};
    }
    Remember();
    m_asset.schemaAsset = guid;
    m_asset.schemaJson.clear();
    m_schema = std::move(schema);
    for (DocumentClip& clip : m_clips) {
        std::erase_if(clip.tags, [&](const std::string& tag) {
            return std::ranges::find(m_schema.tags, tag) == m_schema.tags.end();
        });
    }
    StoreRules();
    Revalidate();
    return {};
}

DocumentResult PoseDatabaseDocument::SetAnimationLibrary(const AssetId guid, const std::filesystem::path& libraryPath) {
    std::vector<DocumentClip> clips;
    if (DocumentResult read = ReadClips(guid, libraryPath, m_io, m_asset, clips); !read.IsOk()) {
        return read;
    }
    Remember();
    m_asset.animationLibrary = guid;
    m_clips = std::move(clips);
    StoreRules();
    return {};
}

void PoseDatabaseDocument::ClearAnimationLibrary() {
    if (m_asset.animationLibrary == 0U && m_clips.empty()) {
        return;
    }
    Remember();
    m_asset.animationLibrary = 0U;
    m_clips.clear();
    m_asset.clipRules.clear();
}

bool PoseDatabaseDocument::SetClipEnabled(const AssetId clip, const bool enabled) {
    DocumentClip* const found = Find(clip);
    if (found == nullptr || found->enabled == enabled) {
        return found != nullptr;
    }
    Remember();
    found->enabled = enabled;
    StoreRules();
    return true;
}

bool PoseDatabaseDocument::SetClipLooping(const AssetId clip, const bool looping) {
    DocumentClip* const found = Find(clip);
    if (found == nullptr || found->looping == looping) {
        return found != nullptr;
    }
    Remember();
    found->looping = looping;
    StoreRules();
    return true;
}

bool PoseDatabaseDocument::SetClipMirrored(const AssetId clip, const bool mirrored) {
    DocumentClip* const found = Find(clip);
    if (found == nullptr || found->mirrored == mirrored) {
        return found != nullptr;
    }
    Remember();
    found->mirrored = mirrored;
    StoreRules();
    return true;
}

bool PoseDatabaseDocument::SetClipTimeWarps(const AssetId clip, std::vector<float> warps) {
    DocumentClip* const found = Find(clip);
    if (found == nullptr || !TimeWarpsProblem(warps).empty()) {
        return false;
    }
    if (found->timeWarps == warps) {
        return true;
    }
    Remember();
    found->timeWarps = std::move(warps);
    StoreRules();
    return true;
}

std::string PoseDatabaseDocument::SetMirror(const std::string& axis, std::vector<std::pair<std::string, std::string>> pairs) {
    if (std::string problem = MirrorProblem(axis, pairs); !problem.empty()) {
        return problem;
    }
    if (m_asset.mirrorAxis == axis && m_asset.mirrorPairs == pairs) {
        return {};
    }
    Remember();
    m_asset.mirrorAxis = axis;
    m_asset.mirrorPairs = std::move(pairs);
    return {};
}

std::size_t PoseDatabaseDocument::BuiltClipCount() const noexcept {
    std::size_t count = 0U;
    for (const DocumentClip& clip : m_clips) {
        if (clip.enabled) {
            count += (1U + clip.timeWarps.size()) * (clip.mirrored ? 2U : 1U);
        }
    }
    return count;
}

bool PoseDatabaseDocument::SetClipRequirements(const AssetId clip, std::vector<std::string> requirements) {
    DocumentClip* const found = Find(clip);
    if (found == nullptr || requirements.size() > kMaximumRuleRequirements) {
        return false;
    }
    for (const std::string& requirement : requirements) {
        if (!ParseRequirement(requirement).problem.empty()) {
            return false;
        }
    }
    if (found->requirements == requirements) {
        return true;
    }
    Remember();
    found->requirements = std::move(requirements);
    StoreRules();
    return true;
}

bool PoseDatabaseDocument::SetClipTags(const AssetId clip, std::vector<std::string> tags) {
    DocumentClip* const found = Find(clip);
    if (found == nullptr) {
        return false;
    }
    std::ranges::sort(tags);
    tags.erase(std::unique(tags.begin(), tags.end()), tags.end());
    for (const std::string& tag : tags) {
        if (std::ranges::find(m_schema.tags, tag) == m_schema.tags.end()) {
            return false;
        }
    }
    if (found->tags == tags) {
        return true;
    }
    Remember();
    found->tags = std::move(tags);
    StoreRules();
    return true;
}

bool PoseDatabaseDocument::UpdateClipTags(const std::vector<AssetId>& clips, const std::vector<std::string>& add,
                                          const std::vector<std::string>& remove) {
    const auto known = [this](const auto& tag) { return std::ranges::find(m_schema.tags, tag) != m_schema.tags.end(); };
    if (clips.empty() || !std::ranges::all_of(add, known) || !std::ranges::all_of(remove, known) ||
        std::ranges::any_of(add, [&](const auto& tag) { return std::ranges::find(remove, tag) != remove.end(); })) return false;

    std::unordered_set<AssetId> ids(clips.begin(), clips.end());
    std::vector<std::pair<std::size_t, std::vector<std::string>>> edits;
    for (std::size_t i = 0; i < m_clips.size(); ++i) {
        const auto& clip = m_clips[i];
        if (!ids.erase(clip.clip)) continue;
        auto next = clip.tags;
        std::erase_if(next, [&](const auto& tag) { return std::ranges::find(remove, tag) != remove.end(); });
        for (const auto& tag : add) {
            if (std::ranges::find(next, tag) == next.end()) next.push_back(tag);
        }
        if (next != clip.tags) {
            std::ranges::sort(next);
            edits.emplace_back(i, std::move(next));
        }
    }
    if (!ids.empty()) return false;
    if (!edits.empty()) {
        Remember();
        for (auto& [index, tags] : edits) m_clips[index].tags = std::move(tags);
        StoreRules();
    }
    return true;
}

bool PoseDatabaseDocument::SetAllClipsEnabled(const bool enabled) {
    if (m_clips.empty() || std::ranges::all_of(m_clips, [&](const DocumentClip& c) { return c.enabled == enabled; })) {
        return !m_clips.empty();
    }
    Remember();
    for (DocumentClip& clip : m_clips) {
        clip.enabled = enabled;
    }
    StoreRules();
    return true;
}

bool PoseDatabaseDocument::SetCategories(std::vector<CategoryRule> categories) {
    PoseDatabaseFile candidate = m_asset;
    candidate.categories = std::move(categories);
    if (!IsPoseDatabaseFileValid(candidate)) {
        return false;
    }
    if (candidate.categories != m_asset.categories) {
        Remember();
        m_asset.categories = std::move(candidate.categories);
    }
    return true;
}

std::string PoseDatabaseDocument::CategoryProblem(const std::string& id) const {
    const auto found = std::ranges::find_if(m_asset.categories, [&](const CategoryRule& c) { return c.id == id; });
    if (found == m_asset.categories.end()) {
        return {};
    }
    const MovementParseResult parsed = ParseMovementCategory(found->id, found->text);
    if (!parsed.problem.empty()) {
        return parsed.problem;
    }
    if (parsed.category.tags.empty()) {
        return "it names no tags, so it would search nothing";
    }
    for (const std::string& tag : parsed.category.tags) {
        if (std::ranges::find(m_schema.tags, tag) == m_schema.tags.end()) {
            return "the schema has no tag \"" + tag + "\"";
        }
    }
    return {};
}

bool PoseDatabaseDocument::SetQuantization(const std::string& quantization) {
    PoseDatabaseFile candidate = m_asset;
    candidate.quantization = quantization;
    if (!IsPoseDatabaseFileValid(candidate)) {
        return false;
    }
    if (quantization != m_asset.quantization) {
        Remember();
        m_asset.quantization = quantization;
    }
    return true;
}

bool PoseDatabaseDocument::SetIndex(const std::string& index) {
    PoseDatabaseFile candidate = m_asset;
    candidate.index = index;
    if (!IsPoseDatabaseFileValid(candidate)) {
        return false;
    }
    if (index != m_asset.index) {
        Remember();
        m_asset.index = index;
    }
    return true;
}

void PoseDatabaseDocument::EditSchema(const std::function<void(PoseSchema&)>& edit) {
    PoseSchema candidate = m_schema;
    edit(candidate);
    if (candidate == m_schema) {
        return;
    }
    Remember();
    // Editing from the legacy database inspector forks a shared schema rather than changing
    // the standalone asset used by other databases.
    m_asset.schemaAsset = 0U;
    m_schema = std::move(candidate);
    m_asset.schemaJson = SerializePoseSchema(m_schema);
    // A tag the schema no longer has cannot stay on a clip.
    for (DocumentClip& clip : m_clips) {
        std::erase_if(clip.tags, [&](const std::string& tag) { return std::ranges::find(m_schema.tags, tag) == m_schema.tags.end(); });
    }
    StoreRules();
    Revalidate();
}

std::string MakeBuiltClipId(const std::string& name, const AssetId clip) {
    return name + "@" + std::to_string(clip);
}

std::optional<AssetId> ParseBuiltClipId(const std::string& id) {
    const std::size_t at = id.rfind('@');
    if (at == std::string::npos || at + 1U >= id.size()) {
        return std::nullopt;
    }
    AssetId value = 0U;
    for (std::size_t i = at + 1U; i < id.size(); ++i) {
        const char c = id[i];
        if (c < '0' || c > '9' || value > (std::numeric_limits<AssetId>::max() - static_cast<AssetId>(c - '0')) / 10U) {
            return std::nullopt;
        }
        value = value * 10U + static_cast<AssetId>(c - '0');
    }
    return value == 0U ? std::nullopt : std::optional<AssetId>{value};
}

DocumentResult PoseDatabaseDocument::PrepareBuild(Api::BuildRequest& outRequest) const {
    if (m_asset.animationLibrary == 0U) {
        return Fail(DocumentCode::NoLibrary, "Choose an animation library to build from.");
    }
    if (!m_schemaProblem.empty()) {
        return Fail(DocumentCode::InvalidSchema, "The schema is not valid: " + m_schemaProblem);
    }
    Api::BuildRequest plan;
    plan.schema = m_schema;
    plan.quantization = m_asset.quantization;
    plan.index = m_asset.index;
    plan.output = OutputPath();
    for (const DocumentClip& clip : m_clips) {
        if (!clip.enabled) {
            continue;
        }
        const std::string file = m_io.resolve ? m_io.resolve(clip.clip) : std::string{};
        std::shared_ptr<const PoseClip> loaded = file.empty() || !m_io.loadClip ? nullptr : m_io.loadClip(file);
        if (loaded == nullptr) {
            return Fail(DocumentCode::ClipUnreadable, "The clip \"" + clip.name + "\" could not be read.");
        }
        std::uint32_t mask = 0U;
        for (const std::string& tag : clip.tags) {
            const auto at = std::ranges::find(m_schema.tags, tag);
            if (at == m_schema.tags.end()) {
                return Fail(DocumentCode::UnknownTag, "The clip \"" + clip.name + "\" has the tag \"" + tag + "\", which the schema does not.");
            }
            mask |= 1U << static_cast<std::uint32_t>(at - m_schema.tags.begin());
        }
        if (clip.mirrored && m_asset.mirrorPairs.empty()) {
            return Fail(DocumentCode::NoMirrorPairs, "The clip \"" + clip.name + "\" has a mirrored copy, but no left/right joint pairs are set.");
        }
        plan.clips.push_back(Api::BuildClip{std::make_shared<BuiltClip>(std::move(loaded), MakeBuiltClipId(clip.name, clip.clip)), clip.looping, mask,
                                            clip.mirrored, clip.timeWarps});
    }
    plan.mirrorAxis = m_asset.mirrorAxis;
    plan.mirrorPairs = m_asset.mirrorPairs;
    if (plan.clips.empty()) {
        return Fail(DocumentCode::NoClips, "No clip is switched on.");
    }
    outRequest = std::move(plan);
    return {};
}

namespace {

constexpr std::string_view kPoseSchemaAssetFormat = "ae-pose-schema-v1";
constexpr std::size_t kMaximumPoseSchemaAssetBytes = 512U * 1024U;

} // namespace

std::string SerializePoseSchemaAsset(const PoseSchema& schema) {
    if (!ValidatePoseSchema(schema).IsValid()) {
        return {};
    }
    return Json{{"format", kPoseSchemaAssetFormat}, {"schema", SerializePoseSchema(schema)}}.dump();
}

bool ParsePoseSchemaAsset(const std::string& payload, PoseSchema& out) {
    if (payload.empty() || payload.size() > kMaximumPoseSchemaAssetBytes) {
        return false;
    }
    try {
        const Json document = Json::parse(payload);
        if (!document.is_object() || document.value("format", std::string{}) != kPoseSchemaAssetFormat ||
            !document.contains("schema") || !document["schema"].is_string()) {
            return false;
        }
        PoseSchema candidate;
        if (!ParsePoseSchema(document["schema"].get<std::string>(), candidate).IsValid()) {
            return false;
        }
        out = std::move(candidate);
        return true;
    } catch (const std::exception&) {
        return false;
    }
}

bool CreateStarterPoseSchema(const DocumentIo& io, const std::filesystem::path& path) {
    if (!io.write || path.extension() != kPoseSchemaExtension) {
        return false;
    }
    const std::string payload = SerializePoseSchemaAsset(Api::MakeStarterSchema());
    return !payload.empty() && io.write(Utf8(path), kPoseSchemaKind, payload);
}

PoseSchemaDocument::PoseSchemaDocument(DocumentIo io) : m_io(std::move(io)) {}

DocumentResult PoseSchemaDocument::Open(const std::filesystem::path& path) {
    if (!m_io.read) {
        return Fail(DocumentCode::CannotRead, "No asset reader is available.");
    }
    const std::optional<std::string> payload = m_io.read(Utf8(path), kPoseSchemaKind);
    PoseSchema candidate;
    if (!payload || !ParsePoseSchemaAsset(*payload, candidate)) {
        return Fail(DocumentCode::CannotRead, "The Pose Schema asset could not be read or is invalid.");
    }
    m_path = path;
    m_schema = std::move(candidate);
    m_saved = m_schema;
    m_open = true;
    m_undo.clear();
    m_redo.clear();
    Revalidate();
    return {};
}

DocumentResult PoseSchemaDocument::Save() {
    if (!m_open || !m_io.write) {
        return Fail(DocumentCode::CannotWrite, "The Pose Schema document is not open or has no asset writer.");
    }
    Revalidate();
    if (!m_validation.IsValid()) {
        return Fail(DocumentCode::InvalidSchema, m_validation.field + ": " + m_validation.message);
    }
    const std::string payload = SerializePoseSchemaAsset(m_schema);
    if (payload.empty() || !m_io.write(Utf8(m_path), kPoseSchemaKind, payload)) {
        return Fail(DocumentCode::CannotWrite, "The Pose Schema asset could not be saved.");
    }
    m_saved = m_schema;
    return {};
}

void PoseSchemaDocument::Revalidate() {
    m_validation = ValidatePoseSchema(m_schema);
}

void PoseSchemaDocument::Remember() {
    m_undo.push_back(m_schema);
    if (m_undo.size() > kMaximumUndo) {
        m_undo.erase(m_undo.begin());
    }
    m_redo.clear();
}

void PoseSchemaDocument::Edit(const std::function<void(PoseSchema&)>& edit) {
    if (!m_open || !edit) {
        return;
    }
    PoseSchema candidate = m_schema;
    edit(candidate);
    if (candidate == m_schema) {
        return;
    }
    Remember();
    m_schema = std::move(candidate);
    Revalidate();
}

DocumentResult PoseSchemaDocument::SetChannel(int row, const FeatureChannel& channel) {
    if (!m_open || row < -1 || (row >= 0 && static_cast<std::size_t>(row) >= m_schema.channels.size())) {
        return Fail(DocumentCode::InvalidSchema, "Select an existing channel.");
    }
    if (channel.id.empty()) return Fail(DocumentCode::InvalidSchema, "Give this channel an ID.");
    for (std::size_t i = 0; i < m_schema.channels.size(); ++i) {
        if (static_cast<int>(i) != row && m_schema.channels[i].id == channel.id) {
            return Fail(DocumentCode::InvalidSchema, "A channel already uses this ID: " + channel.id);
        }
    }
    Edit([&](PoseSchema& candidate) {
        if (row < 0) {
            candidate.channels.push_back(channel);
            return;
        }
        auto& previous = candidate.channels[static_cast<std::size_t>(row)];
        if (previous.id != channel.id) {
            for (auto& group : candidate.groups) {
                std::replace(group.channels.begin(), group.channels.end(), previous.id, channel.id);
            }
        }
        previous = channel;
    });
    return {};
}

bool PoseSchemaDocument::Undo() {
    if (m_undo.empty()) {
        return false;
    }
    m_redo.push_back(m_schema);
    m_schema = std::move(m_undo.back());
    m_undo.pop_back();
    Revalidate();
    return true;
}

bool PoseSchemaDocument::Redo() {
    if (m_redo.empty()) {
        return false;
    }
    m_undo.push_back(m_schema);
    m_schema = std::move(m_redo.back());
    m_redo.pop_back();
    Revalidate();
    return true;
}

} // namespace AE::PoseDrive
