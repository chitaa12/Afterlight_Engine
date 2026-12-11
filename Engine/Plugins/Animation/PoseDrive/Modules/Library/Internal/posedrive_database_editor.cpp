// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "posedrive_database_editor.h"
#include "posedrive_preview_trajectory.h"

#include "posedrive_ae_clip.h"
#include "posedrive_editor_io.h"
#include "posedrive_feature_vector.h"
#include "posedrive_movement.h"
#include "posedrive_runtime_databases.h"
#include "posedrive_search.h"
#include "posedrive_pose_search_editor.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <new>
#include <optional>
#include <string_view>
#include <type_traits>
#include <system_error>
#include <utility>

namespace AE::PoseDrive {

namespace {

constexpr float kGhostSpacing = 1.0F;
constexpr std::array<const char*, 3> kQuantizationNames{"float32", "float16", "uint8"};
constexpr std::array<const char*, 2> kMirrorAxisNames{"x", "z"};
constexpr std::array<const char*, 4> kIndexNames{"auto", "linear", "kd", "vp"};
constexpr std::array<ChannelKind, 15> kChannelKinds{ChannelKind::JointPosition, ChannelKind::JointVelocity,
                                                   ChannelKind::RootVelocity, ChannelKind::TrajectoryPosition,
                                                   ChannelKind::TrajectoryFacing, ChannelKind::FacingAngle,
                                                   ChannelKind::ClipTime, ChannelKind::JointDistance,
                                                   ChannelKind::JointRotation, ChannelKind::JointAcceleration,
                                                   ChannelKind::AngularVelocity, ChannelKind::FootContact,
                                                   ChannelKind::GaitPhase, ChannelKind::TimeToMarker,
                                                   ChannelKind::CurveValue};

[[nodiscard]] std::string JoinStrings(const std::vector<std::string>& values);
[[nodiscard]] std::string Lower(std::string text);


[[nodiscard]] std::string Trim(std::string_view text) {
    std::size_t begin = 0U;
    std::size_t end = text.size();
    while (begin < end && std::isspace(static_cast<unsigned char>(text[begin])) != 0) {
        ++begin;
    }
    while (end > begin && std::isspace(static_cast<unsigned char>(text[end - 1U])) != 0) {
        --end;
    }
    return std::string(text.substr(begin, end - begin));
}

[[nodiscard]] std::vector<std::string> SplitList(std::string_view text) {
    std::vector<std::string> out;
    std::size_t start = 0U;
    while (start <= text.size()) {
        std::size_t comma = text.find(',', start);
        if (comma == std::string_view::npos) {
            comma = text.size();
        }
        std::string item = Trim(text.substr(start, comma - start));
        if (!item.empty()) {
            out.push_back(std::move(item));
        }
        start = comma + 1U;
    }
    return out;
}

[[nodiscard]] bool ParseFloat(std::string_view text, float& out) {
    const std::string trimmed = Trim(text);
    if (trimmed.empty()) {
        return false;
    }
    char* end = nullptr;
    const float value = std::strtof(trimmed.c_str(), &end);
    if (end != trimmed.c_str() + trimmed.size() || !std::isfinite(value)) {
        return false;
    }
    out = value;
    return true;
}

[[nodiscard]] std::string FormatFloat(const float value) {
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%g", static_cast<double>(value));
    return buffer;
}

[[nodiscard]] std::string JoinFloats(const std::vector<float>& values) {
    std::string out;
    for (std::size_t i = 0U; i < values.size(); ++i) {
        out += (i == 0U ? "" : ", ") + FormatFloat(values[i]);
    }
    return out;
}

/// "LeftFoot=RightFoot, LeftHand=RightHand" as pairs; false when an entry has no two names around its "=".
[[nodiscard]] bool ParsePairs(std::string_view text, std::vector<std::pair<std::string, std::string>>& out) {
    out.clear();
    for (const std::string& entry : SplitList(text)) {
        const std::size_t at = entry.find('=');
        if (at == std::string::npos) {
            return false;
        }
        std::string left = Trim(std::string_view(entry).substr(0U, at));
        std::string right = Trim(std::string_view(entry).substr(at + 1U));
        if (left.empty() || right.empty()) {
            return false;
        }
        out.emplace_back(std::move(left), std::move(right));
    }
    return true;
}

[[nodiscard]] std::string JoinPairs(const std::vector<std::pair<std::string, std::string>>& pairs) {
    std::string out;
    for (const auto& [left, right] : pairs) {
        out += (out.empty() ? "" : ", ") + left + "=" + right;
    }
    return out;
}

/// What the Copies column and the status line say of a clip: "mirror, 0.5x 2x".
[[nodiscard]] std::string CopiesText(const DocumentClip& clip) {
    std::string out = clip.mirrored ? "mirror" : "";
    for (const float warp : clip.timeWarps) {
        out += (out.empty() ? "" : ", ") + FormatFloat(warp) + "x";
    }
    return out;
}

[[nodiscard]] std::string MotionText(const DocumentClip& clip) {
    if (!clip.metadataValid) {
        return clip.missing ? "Missing" : "Unknown";
    }
    std::vector<std::string> kinds;
    if (clip.hasBones) kinds.emplace_back("Skeletal");
    if (clip.objectSampleCount > 0U || clip.objectTrackCount > 0U) kinds.emplace_back("Object");
    if (clip.morphTrackCount > 0U) kinds.emplace_back("Facial");
    std::string out = kinds.empty() ? "No tracks" : JoinStrings(kinds);
    out += " · " + FormatFloat(static_cast<float>(clip.durationSeconds)) + "s";
    if (clip.eventCount > 0U) out += " · " + std::to_string(clip.eventCount) + " events";
    return out;
}

[[nodiscard]] bool MatchesClipFilter(const DocumentClip& clip, const std::string& query) {
    if (Trim(query).empty()) return true;

    std::string searchable = Lower(clip.name);
    const auto append = [&searchable](const std::vector<std::string>& values) {
        for (const std::string& value : values) searchable += " " + Lower(value);
    };
    append(clip.tags);
    append(clip.requirements);
    if (clip.missing) searchable += " missing";
    if (clip.metadataValid) {
        if (clip.hasBones) searchable += " skeletal bones";
        if (clip.hasRest) searchable += " rest skeleton";
        if (clip.conformed) searchable += " conformed retargeted";
        if (clip.objectSampleCount > 0U || clip.objectTrackCount > 0U) searchable += " object transform";
        if (clip.morphTrackCount > 0U) searchable += " facial morph blendshape";
        if (clip.eventCount > 0U) searchable += " events markers";
        searchable += " " + FormatFloat(static_cast<float>(clip.durationSeconds));
        searchable += " " + std::to_string(clip.boneTrackCount) + " bones";
        searchable += " " + std::to_string(clip.restBoneCount) + " restbones";
    }

    const auto hasTag = [&clip](const std::string& value) {
        return std::ranges::any_of(clip.tags, [&](const std::string& tag) {
            return Lower(tag).find(value) != std::string::npos;
        });
    };
    const auto numericMatch = [](const std::string& token, const std::string& key, const double actual) {
        if (!token.starts_with(key)) return std::optional<bool>{};
        const std::string expression = token.substr(key.size());
        std::size_t opSize = 0U;
        enum class Op { Equal, Greater, GreaterEqual, Less, LessEqual } op = Op::Equal;
        if (expression.starts_with(">=")) { op = Op::GreaterEqual; opSize = 2U; }
        else if (expression.starts_with("<=")) { op = Op::LessEqual; opSize = 2U; }
        else if (expression.starts_with(">")) { op = Op::Greater; opSize = 1U; }
        else if (expression.starts_with("<")) { op = Op::Less; opSize = 1U; }
        else if (expression.starts_with("=")) { op = Op::Equal; opSize = 1U; }
        else return std::optional<bool>{};
        float expected = 0.0F;
        if (!ParseFloat(std::string_view(expression).substr(opSize), expected)) return std::optional<bool>{false};
        switch (op) {
        case Op::Equal: return std::optional<bool>{std::abs(actual - expected) <= 0.0001};
        case Op::Greater: return std::optional<bool>{actual > expected};
        case Op::GreaterEqual: return std::optional<bool>{actual >= expected};
        case Op::Less: return std::optional<bool>{actual < expected};
        case Op::LessEqual: return std::optional<bool>{actual <= expected};
        }
        return std::optional<bool>{false};
    };

    // All terms are ANDed. Field terms provide precise filters; plain terms search names,
    // tags, requirements and the metadata that is actually available from the host.
    const std::string normalized = Lower(query);
    std::size_t start = 0U;
    while (start < normalized.size()) {
        while (start < normalized.size() && std::isspace(static_cast<unsigned char>(normalized[start])) != 0) ++start;
        if (start == normalized.size()) break;
        std::size_t finish = start;
        while (finish < normalized.size() && std::isspace(static_cast<unsigned char>(normalized[finish])) == 0) ++finish;
        const std::string token = normalized.substr(start, finish - start);
        bool matched = false;

        if (token.starts_with("tag:")) {
            const std::string value = token.substr(4U);
            matched = !value.empty() && hasTag(value);
        } else if (token.starts_with("needs:") || token.starts_with("req:")) {
            const std::size_t prefix = token.starts_with("needs:") ? 6U : 4U;
            const std::string value = token.substr(prefix);
            matched = !value.empty() && std::ranges::any_of(clip.requirements, [&](const std::string& requirement) {
                return Lower(requirement).find(value) != std::string::npos;
            });
        } else if (token == "status:missing" || token == "missing:true") {
            matched = clip.missing;
        } else if (token == "status:ready" || token == "missing:false") {
            matched = !clip.missing && clip.metadataValid;
        } else if (token == "status:unknown") {
            matched = !clip.missing && !clip.metadataValid;
        } else if (token == "type:skeletal" || token == "type:bone") {
            matched = clip.metadataValid && clip.hasBones;
        } else if (token == "type:object") {
            matched = clip.metadataValid && (clip.objectSampleCount > 0U || clip.objectTrackCount > 0U);
        } else if (token == "type:facial" || token == "type:morph") {
            matched = clip.metadataValid && clip.morphTrackCount > 0U;
        } else if (token == "conformed:true") {
            matched = clip.metadataValid && clip.conformed;
        } else if (token == "conformed:false") {
            matched = clip.metadataValid && !clip.conformed;
        } else if (const auto value = numericMatch(token, "duration", clip.durationSeconds); value.has_value()) {
            matched = clip.metadataValid && *value;
        } else if (const auto value = numericMatch(token, "events", static_cast<double>(clip.eventCount)); value.has_value()) {
            matched = clip.metadataValid && *value;
        } else if (const auto value = numericMatch(token, "bones", static_cast<double>(clip.restBoneCount)); value.has_value()) {
            matched = clip.metadataValid && *value;
        } else {
            matched = searchable.find(token) != std::string::npos;
        }

        if (!matched) return false;
        start = finish;
    }
    return true;
}

[[nodiscard]] std::string JoinStrings(const std::vector<std::string>& values) {
    std::string out;
    for (std::size_t i = 0U; i < values.size(); ++i) {
        out += (i == 0U ? "" : ", ") + values[i];
    }
    return out;
}

[[nodiscard]] int IndexOf(const char* const* names, const std::size_t count, const std::string& value) {
    for (std::size_t i = 0U; i < count; ++i) {
        if (value == names[i]) {
            return static_cast<int>(i);
        }
    }
    return 0;
}

[[nodiscard]] std::string Lower(std::string text) {
    std::ranges::transform(text, text.begin(), [](const unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

[[nodiscard]] std::string FileStem(const std::string& path) {
    return PathToUtf8(PathFromUtf8(path).stem());
}

[[nodiscard]] ae::Widget Dim(const std::string& text, const std::string& font = "small") {
    ae::Widget label = ae::Label(text);
    label.Font(font).Color("dim");
    return label;
}

[[nodiscard]] ae::Widget Heading(const std::string& text) {
    ae::Widget label = ae::Label(text);
    label.Font("semibold");
    return label;
}

[[nodiscard]] ae::Slot Centre() {
    return ae::Slot::Aligned(AE_ALIGN_START, AE_ALIGN_CENTER);
}

/// A labelled row of a form: the name on the left, the widget taking the rest.
[[nodiscard]] ae::Widget Row(const std::string& name, const ae::Widget& widget, const std::string& tooltip = {}) {
    ae::Widget row = ae::HBox(8.0);
    ae::Widget label = ae::Label(name);
    label.FixedWidth(104.0).Color("dim");
    if (!tooltip.empty()) {
        label.Tooltip(tooltip);
    }
    row.Add(label, Centre());
    row.Add(widget, ae::Slot::Fill().Stretch(1.0F));
    return row;
}

/// A weak reference to `self`: a callback made with it does nothing once the editor is gone.
template <class F>
[[nodiscard]] auto Guard(const std::weak_ptr<DatabaseEditor>& weak, F fn) {
    return [weak, fn = std::move(fn)](auto&&... args) {
        using Result = std::invoke_result_t<const F&, DatabaseEditor&, decltype(args)&...>;
        if (const std::shared_ptr<DatabaseEditor> self = weak.lock()) {
            return fn(*self, args...);
        }
        if constexpr (!std::is_void_v<Result>) {
            return Result{};
        }
    };
}

} // namespace

DatabaseEditor::DatabaseEditor(std::string path) : m_path(std::move(path)), m_document(MakeEditorIo()) {}

DatabaseEditor::~DatabaseEditor() {
    if (m_job.build) m_job.build->Cancel();
}

bool DatabaseEditor::Start() {
    const DocumentResult result = m_document.Open(PathFromUtf8(m_path));
    if (!result.IsOk()) {
        m_error = result.message;
        return false;
    }
    return true;
}

bool DatabaseEditor::IsBuilding() const noexcept {
    return m_job.build != nullptr;
}

// ------------------------------------------------------------------------------------------------ widgets

ae::Widget DatabaseEditor::Toolbar() {
    return BuildToolbar();
}

ae::Widget DatabaseEditor::Body(const bool toolbar) {
    ae::Widget window = ae::VBox();
    if (toolbar) {
        ae::Widget bar = ae::Panel();
        bar.Add(BuildToolbar());
        window.Add(bar);
    }
    const auto weak = weak_from_this();
    auto sidebar = ae::VBox(4.0);
    m_workspacePages = ae::Stack();
    m_workspacePages.Add(BuildLeft());
    m_workspacePages.Add(ae::Scroll().Add(BuildRight()));
#ifdef __ANDROID__
    m_workspaceTabs = ae::Segmented({"Clips", "Details", "Preview", "Analysis"}, 0);
    m_workspacePages.Add(BuildCenter());
    m_workspacePages.Add(BuildAnalysisPane());
#else
    m_workspaceTabs = ae::Segmented({"Clips", "Details"}, 0);
#endif
    m_workspaceTabs.OnChanged(Guard(weak, [](DatabaseEditor& self, const ae::Event& e) {
        self.ShowWorkspacePage(e.row);
    }));
    ShowWorkspacePage(0);
    sidebar.Add(m_workspaceTabs);
    sidebar.Add(m_workspacePages, ae::Slot::Fill());
#ifdef __ANDROID__
    window.Add(sidebar, ae::Slot::Fill());
#else
    auto body = ae::SplitH();
    body.Add(ae::Panel().Add(sidebar), ae::Slot::Pane(360.0F, 220.0F));
    body.Add(BuildCenter(), ae::Slot::Pane(0.0F, 230.0F).Stretch(1.0F));
    window.Add(body, ae::Slot::Fill());
#endif

    auto progressRow = ae::HBox(6.0);
    m_progress = ae::Progress();
    m_progress.Visible(false);
    m_progressText = Dim("");
    m_progressText.Visible(false);
    progressRow.Add(m_progress, ae::Slot::Aligned(AE_ALIGN_FILL, AE_ALIGN_CENTER).Stretch(1.0F));
    progressRow.Add(m_progressText, Centre());
    window.Add(progressRow);
    m_status = Dim("");
    ae::Widget footer = ae::HBox(8.0);
    footer.Add(m_status, ae::Slot::Aligned(AE_ALIGN_FILL, AE_ALIGN_CENTER).Stretch(1.0F).Margin(8.0F, 2.0F, 8.0F, 2.0F));
    window.Add(footer);
    m_shownRevision = 0U;
    return window;
}

void DatabaseEditor::ShowWorkspacePage(const int page) {
    m_workspacePage = page;
    m_workspaceTabs.Selected(page);
    m_workspacePages.Selected(page);
#ifdef __ANDROID__
    // The viewport compositor sees the view's own visibility, not the active
    // Stack page. Hide it explicitly so its old rectangle can't cover controls.
    if (m_view) {
        auto viewport = m_view.GetWidget();
        viewport.Visible(page == 2); // Preview
    }
#endif
}

ae::Widget DatabaseEditor::BuildToolbar() {
    const std::weak_ptr<DatabaseEditor> weak = weak_from_this();
    ae::Widget row = ae::HBox(4.0);
    row.Padding(4.0);

    m_saveButton = ae::ToolButton("save", "Save the database", "Save");
    m_saveButton.OnClick(Guard(weak, [](DatabaseEditor& self) { self.Save(); }));
    row.Add(m_saveButton, Centre());
    ae::Widget openSearch = ae::ToolButton("search", "Open the dedicated Pose Search workspace", "Pose Search");
    openSearch.OnClick(Guard(weak, [](DatabaseEditor& self) {
        if (self.m_document.IsDirty()) {
            self.Save();
            if (self.m_document.IsDirty()) return;
        }
        static_cast<void>(OpenPoseSearchInWindow(self.m_path));
    }));
    row.Add(openSearch, Centre());
    m_undoButton = ae::ToolButton("undo", "Undo the last edit");
    m_undoButton.OnClick(Guard(weak, [](DatabaseEditor& self) {
        if (self.m_document.Undo()) {
            self.Changed();
        }
    }));
    row.Add(m_undoButton, Centre());
    m_redoButton = ae::ToolButton("redo", "Redo");
    m_redoButton.OnClick(Guard(weak, [](DatabaseEditor& self) {
        if (self.m_document.Redo()) {
            self.Changed();
        }
    }));
    row.Add(m_redoButton, Centre());
    row.Add(ae::Separator(), ae::Slot::Pad(4.0F));

    m_buildButton = ae::Button("Build Database", "play");
    m_buildButton.Style(1).Tooltip("Reads the enabled clips and writes the search database beside this asset");
    m_buildButton.OnClick(Guard(weak, [](DatabaseEditor& self) {
        if (self.IsBuilding()) {
            self.CancelBuild();
        } else {
            self.StartBuild();
        }
    }));
    row.Add(m_buildButton, Centre());
    return row;
}

ae::Widget DatabaseEditor::BuildLeft() {
    const std::weak_ptr<DatabaseEditor> weak = weak_from_this();
    ae::Widget column = ae::VBox(6.0);
    column.Padding(8.0);

#ifndef __ANDROID__
    column.Add(Heading("Animation Library"));
#endif
    ae::Widget slot = ae::HBox(4.0);
    m_libraryButton = ae::Button("Choose animation library...", "anim_library");
    m_libraryButton.Tooltip("The clips of this library are the clips the database searches");
    m_libraryButton.OnClick(Guard(weak, [](DatabaseEditor& self) { self.ShowLibraryMenu(); }));
    slot.Add(m_libraryButton, ae::Slot::Aligned(AE_ALIGN_FILL, AE_ALIGN_CENTER).Stretch(1.0F));
    ae::Widget clear = ae::ToolButton("close", "Remove the animation library");
    clear.OnClick(Guard(weak, [](DatabaseEditor& self) {
        self.m_document.ClearAnimationLibrary();
        self.Changed();
    }));
    slot.Add(clear, Centre());
#ifndef __ANDROID__
    column.Add(slot);
    column.Add(Heading("Clips"));
#endif
    ae::Widget filter = ae::TextInput("", "Search: name, tag:walk, type:skeletal, duration>=1");
    filter.OnChanged(Guard(weak, [](DatabaseEditor& self, const ae::Event& event) {
        self.m_filter = event.text;
    }));
#ifdef __ANDROID__
    // Retain space for actual clip rows on a short screen rather than stacking
    // two headings, a library row, a filter and a separate selection readout.
    auto tools = ae::HBox(8.0);
    tools.Add(slot, ae::Slot::Fill().Stretch(1.0F));
    tools.Add(filter, ae::Slot::Aligned(AE_ALIGN_FILL, AE_ALIGN_CENTER).Stretch(1.0F));
    column.Add(tools);
#else
    auto tools = ae::HBox(4.0);
    tools.Add(filter, ae::Slot::Aligned(AE_ALIGN_FILL, AE_ALIGN_CENTER).Stretch(1.0F));
    column.Add(tools);
#endif
    auto picks = ae::HBox(5.0);
    m_selectAll = ae::CheckBox("Select all");
    m_selectAll.MinHeight(38).Tooltip("Check all visible animations. Does not change which clips are built.");
    m_selectAll.OnChanged(Guard(weak, [](DatabaseEditor& self, const ae::Event& event) {
        self.m_clipChecks.SetVisible(self.m_visibleIds, event.value != 0.0F);
        self.m_clips.Refresh();
        self.RefreshSelection();
    }));
    picks.Add(m_selectAll, Centre());
    m_editTags = ae::Button("Edit tags…");
    m_editTags.MinHeight(38).Tooltip("Assign tags to the selected clips");
    m_editTags.OnClick(Guard(weak, [](DatabaseEditor& self) { self.EditTags(self.SelectedClips()); }));
    picks.Add(m_editTags, Centre());
    m_clipActions = ae::Button("Clip actions…");
    m_clipActions.MinHeight(38).Tooltip("Include, skip, loop, mirror, or edit clips");
    m_clipActions.OnClick(Guard(weak, [](DatabaseEditor& self) { self.ShowClipMenu(0, 0, true); }));
    picks.Add(m_clipActions, Centre());
    m_selectionLabel = Dim("Check clips to tag them.");
#ifdef __ANDROID__
    picks.Add(m_selectionLabel, ae::Slot::Aligned(AE_ALIGN_FILL, AE_ALIGN_CENTER).Stretch(1.0F));
    column.Add(picks);
#else
    column.Add(picks);
    column.Add(m_selectionLabel);
#endif

    m_clipTableHost = ae::Panel();
    RecreateClipTable();
    column.Add(m_clipTableHost, ae::Slot::Fill());

    m_clipSummary = Dim("");
    column.Add(m_clipSummary);
    return column;
}

void DatabaseEditor::RecreateClipTable() {
    // Table selections and shift anchors are row indices. A new filter or library may
    // put another asset at that same row. Drop the old selection before accepting edits.
    const auto weak = weak_from_this();
    m_clipTableHost.Clear();
    m_clips = ae::Table();
#ifdef __ANDROID__
    // Fit all columns at the narrow landscape size, including the touch check target.
    m_clips.Columns({{"select", "Select", 52.0F, 48.0F, AE_ALIGN_CENTER},
                     {"on", "On", 38.0F, 36.0F, AE_ALIGN_CENTER},
                     {"clip", "Clip", 144.0F, 80.0F, AE_ALIGN_START},
                     {"tags", "Tags", 88.0F, 60.0F, AE_ALIGN_START},
                     {"loop", "Loop", 52.0F, 40.0F, AE_ALIGN_CENTER},
                     {"copies", "Copies", 80.0F, 60.0F, AE_ALIGN_START},
                     {"needs", "Needs", 88.0F, 60.0F, AE_ALIGN_START},
                     {"motion", "Motion", 130.0F, 80.0F, AE_ALIGN_START}});
#else
    m_clips.Columns({{"select", "Select", 58.0F, 48.0F, AE_ALIGN_CENTER},
                     {"on", "On", 44.0F, 36.0F, AE_ALIGN_CENTER},
                     {"clip", "Clip", 240.0F, 80.0F, AE_ALIGN_START},
                     {"tags", "Tags", 140.0F, 60.0F, AE_ALIGN_START},
                     {"loop", "Loop", 52.0F, 40.0F, AE_ALIGN_CENTER},
                     {"copies", "Copies", 120.0F, 60.0F, AE_ALIGN_START},
                     {"needs", "Needs", 150.0F, 60.0F, AE_ALIGN_START},
                     {"motion", "Motion", 150.0F, 80.0F, AE_ALIGN_START}});
#endif
    m_clips.Cells(Guard(weak, [](DatabaseEditor& self, const int row, const int col) -> std::string {
        if (row < 0 || row >= static_cast<int>(self.m_visible.size())) {
            return {};
        }
        const DocumentClip& clip = self.m_document.Clips()[static_cast<std::size_t>(self.m_visible[static_cast<std::size_t>(row)])];
        switch (col) {
        case 0: return self.m_clipChecks.Contains(clip.clip) ? "✓" : "□";
        case 1: return clip.enabled ? "on" : "off";
        case 2: return clip.missing ? clip.name + "  (missing)" : clip.name;
        case 3: return JoinStrings(clip.tags);
        case 4: return clip.looping ? "loop" : "";
        case 5: return CopiesText(clip);
        case 6: return JoinStrings(clip.requirements);
        default: return MotionText(clip);
        }
    }));
    m_clips.OnSelect(Guard(weak, [](DatabaseEditor& self) { self.RefreshSelection(); }));
    m_clips.OnCellClick(Guard(weak, [](DatabaseEditor& self, const ae::Event& event) {
        if (event.row < 0 || static_cast<std::size_t>(event.row) >= self.m_visibleIds.size()) return;
        if (event.column == 0) {
            self.m_clipChecks.Toggle(self.m_visibleIds[static_cast<std::size_t>(event.row)]);
            self.m_clips.Refresh();
        } else {
            self.m_clipChecks.UseFocusIfEmpty();
        }
        self.RefreshSelection();
    }));
    m_clips.OnActivate(Guard(weak, [](DatabaseEditor& self, const ae::Event& event) {
        if (event.column != 0) self.EditTags(self.SelectedClips());
    }));
    m_clips.OnContext(Guard(weak, [](DatabaseEditor& self, const ae::Event& event) { self.ShowClipMenu(event.x, event.y); }));
    m_clipTableHost.Add(m_clips);
}

ae::Widget DatabaseEditor::Field(const std::string& placeholder, std::function<bool(const std::string&)> apply) {
    const std::weak_ptr<DatabaseEditor> weak = weak_from_this();
    ae::Widget input = ae::TextInput("", placeholder);
    // The text goes to the document on Enter or when the field loses the keyboard; a refused value is put back.
    input.OnCommit(Guard(weak, [apply = std::move(apply)](DatabaseEditor& self, const ae::Event& event) {
        if (apply(event.text)) {
            self.Changed();
        } else {
            self.m_shownRevision = 0U;
        }
    }));
    return input;
}

ae::Widget DatabaseEditor::BuildRight() {
    const std::weak_ptr<DatabaseEditor> weak = weak_from_this();
    ae::Widget column = ae::VBox(6.0);
    column.Padding(8.0);
    PoseDatabaseDocument* const document = &m_document;

    m_idField = Field("Database id", [document](const std::string& text) {
        const std::string id = Trim(text);
        if (id.empty() || id == document->Schema().id) {
            return false;
        }
        document->EditSchema([&id](PoseSchema& schema) { schema.id = id; });
        return true;
    });
    m_rateField = Field("Samples per second", [document](const std::string& text) {
        float rate = 0.0F;
        if (!ParseFloat(text, rate) || rate == document->Schema().sampleRate) {
            return false;
        }
        document->EditSchema([rate](PoseSchema& schema) { schema.sampleRate = rate; });
        return true;
    });
    m_rootField = Field("Root joint", [document](const std::string& text) {
        const std::string joint = Trim(text);
        if (joint == document->Schema().rootJoint) {
            return false;
        }
        document->EditSchema([&joint](PoseSchema& schema) { schema.rootJoint = joint; });
        return true;
    });
    m_forwardField = Field("x, y, z", [document](const std::string& text) {
        const std::vector<std::string> parts = SplitList(text);
        float v[3] = {};
        if (parts.size() != 3U || !ParseFloat(parts[0], v[0]) || !ParseFloat(parts[1], v[1]) || !ParseFloat(parts[2], v[2])) {
            return false;
        }
        const Math::Vector3 axis{v[0], v[1], v[2]};
        if (axis == document->Schema().forwardAxis) {
            return false;
        }
        document->EditSchema([axis](PoseSchema& schema) { schema.forwardAxis = axis; });
        return true;
    });
    m_tagsField = Field("comma separated, e.g. walk, run, turn", [document](const std::string& text) {
        std::vector<std::string> tags = SplitList(text);
        if (tags == document->Schema().tags) {
            return false;
        }
        document->EditSchema([&tags](PoseSchema& schema) { schema.tags = std::move(tags); });
        return true;
    });

    column.Add(Heading("Database Details"));
    column.Add(Row("Id", m_idField, "The id nodes and the runtime refer to this database by"));
    column.Add(Row("Sample rate", m_rateField, "Poses are sampled from each clip at this rate"));
    column.Add(Row("Root joint", m_rootField, "Ground position and facing are taken from this joint"));
    column.Add(Row("Forward axis", m_forwardField, "The root joint's own axis that points where the character faces"));
    column.Add(Row("Tags", m_tagsField, "Names a clip may carry; searches can ask for or avoid them"));

    column.Add(Heading("Mirror"));
    m_mirrorAxis = ae::Combo(std::vector<std::string>(kMirrorAxisNames.begin(), kMirrorAxisNames.end()));
    m_mirrorAxis.OnChanged(Guard(weak, [](DatabaseEditor& self, const ae::Event& event) {
        if (event.row >= 0 && event.row < static_cast<int>(kMirrorAxisNames.size())) {
            self.CommitMirror(kMirrorAxisNames[static_cast<std::size_t>(event.row)], JoinPairs(self.m_document.MirrorPairs()));
        }
    }));
    column.Add(Row("Mirror axis", m_mirrorAxis, "The axis a mirrored copy flips: x for a character facing z, z for one facing x"));
    m_mirrorPairs = ae::TextInput("", "LeftFoot=RightFoot, LeftHand=RightHand");
    m_mirrorPairs.OnCommit(Guard(weak, [](DatabaseEditor& self, const ae::Event& event) {
        self.CommitMirror(self.m_document.MirrorAxis(), event.text);
    }));
    column.Add(Row("Joint pairs", m_mirrorPairs, "Left=Right joint names; a mirrored copy swaps each pair. Both joints should share one local-axis convention"));

    column.Add(Heading("Build"));
    m_quantization = ae::Combo(std::vector<std::string>(kQuantizationNames.begin(), kQuantizationNames.end()));
    m_quantization.OnChanged(Guard(weak, [](DatabaseEditor& self, const ae::Event& event) {
        if (event.row >= 0 && event.row < static_cast<int>(kQuantizationNames.size()) &&
            self.m_document.SetQuantization(kQuantizationNames[static_cast<std::size_t>(event.row)])) {
            self.Changed();
        }
    }));
    column.Add(Row("Quantization", m_quantization, "float32 is exact; float16 and uint8 are smaller and faster"));
    m_index = ae::Combo(std::vector<std::string>(kIndexNames.begin(), kIndexNames.end()));
    m_index.OnChanged(Guard(weak, [](DatabaseEditor& self, const ae::Event& event) {
        if (event.row >= 0 && event.row < static_cast<int>(kIndexNames.size()) &&
            self.m_document.SetIndex(kIndexNames[static_cast<std::size_t>(event.row)])) {
            self.Changed();
        }
    }));
    column.Add(Row("Index", m_index, "auto times each exact index on this database and keeps the fastest"));
    m_buildSummary = Dim("");
    column.Add(m_buildSummary);
    return column;
}

ae::Widget DatabaseEditor::BuildCenter() {
    const std::weak_ptr<DatabaseEditor> weak = weak_from_this();
    ae::Widget column = ae::VBox();
    if (m_view) {
        column.Add(m_view.GetWidget(), ae::Slot::Fill());
    } else {
        column.Add(Dim("The editor cannot show a 3D preview."), ae::Slot::Fill());
    }

    // Transport: play / pause, the scrubber and the clock.
    ae::Widget transport = ae::HBox(6.0);
    transport.Padding(6.0);
    m_playButton = ae::ToolButton("pause", "Play or pause the preview");
    m_playButton.OnClick(Guard(weak, [](DatabaseEditor& self) { self.m_playing = !self.m_playing; }));
    transport.Add(m_playButton, Centre());
    m_scrubber = ae::Slider(0.0, 1.0, 0.0);
    m_scrubber.OnChanged(Guard(weak, [](DatabaseEditor& self, const ae::Event& event) {
        self.m_seeking = true;
        self.m_time = static_cast<double>(event.value) * (self.m_previewClip ? self.m_previewClip->Duration() : 0.0);
    }));
    m_scrubber.OnCommit(Guard(weak, [](DatabaseEditor& self, const ae::Event&) { self.m_seeking = false; }));
    transport.Add(m_scrubber, ae::Slot::Aligned(AE_ALIGN_FILL, AE_ALIGN_CENTER).Stretch(1.0F));
    m_clock = Dim("0.00 / 0.00 s", "regular");
    transport.Add(m_clock, Centre());
    m_trajectoryBox = ae::CheckBox("Trajectory", true);
    m_trajectoryBox.Tooltip("Show the root at the Schema offsets: dashed before now, solid after now");
    m_trajectoryBox.Enabled(m_view.SupportsLines());
    m_bonesBox = ae::CheckBox("Bones", true);
    auto overlays = ae::HBox(10.0);
    overlays.Padding(6.0);
    overlays.Add(m_trajectoryBox, Centre());
    overlays.Add(m_bonesBox, Centre());
#ifndef __ANDROID__
    overlays.Add(Dim("Dashed: history  |  Solid: future  |  Diamond: now"), Centre());
#endif
    column.Add(transport);
    column.Add(overlays);
#ifdef __ANDROID__
    column.Add(Dim("Past: dashed   ·   Future: solid   ·   Now: diamond"));
    // The full-height preview keeps its transport visible on short landscape
    // displays. The same channel/search tools live in the Analysis workspace.
    return column;
#else
    ae::Widget split = ae::SplitV();
    split.Add(column, ae::Slot::Pane(0.0F, 240.0F).Stretch(1.0F));
    split.Add(BuildAnalysisPane(), ae::Slot::Pane(250.0F, 120.0F));
    return split;
#endif
}

ae::Widget DatabaseEditor::BuildAnalysisPane() {
    const std::weak_ptr<DatabaseEditor> weak = weak_from_this();
    // Show one analysis tool at a time.
    ae::Widget bottom = ae::VBox();
    m_bottomTabs = ae::Segmented({"Channels", "Statistics", "Search"}, 0);
    m_bottomTabs.OnChanged(Guard(weak, [](DatabaseEditor& self, const ae::Event& event) { self.ShowBottomTab(event.row); }));
    ae::Widget tabRow = ae::HBox();
    tabRow.Padding(6.0);
    tabRow.Add(m_bottomTabs, Centre());
    bottom.Add(tabRow);
    m_bottomStack = ae::Stack();
    m_bottomStack.Add(BuildChannelsPane());
    m_bottomStack.Add(ae::Scroll().Add(BuildStatisticsPane()));
    m_bottomStack.Add(BuildSearchPane());
    bottom.Add(ae::Panel().Add(m_bottomStack), ae::Slot::Fill());
    ShowBottomTab(0);

    return bottom;
}

ae::Widget DatabaseEditor::BuildStatisticsPane() {
    ae::Widget column = ae::VBox(4.0);
    column.Padding(10.0);
    m_statRows.clear();
    for (int i = 0; i < 6; ++i) {
        ae::Widget row = ae::Label("");
        m_statRows.push_back(row);
        column.Add(row);
    }
    return column;
}

void DatabaseEditor::ShowBottomTab(const int tab) {
    if (m_bottomStack) {
        m_bottomStack.Selected(std::max(0, tab));
    }
    if (m_bottomTabs) {
        m_bottomTabs.Selected(std::max(0, tab));
    }
}

ae::Widget DatabaseEditor::BuildChannelsPane() {
    const std::weak_ptr<DatabaseEditor> weak = weak_from_this();
    ae::Widget column = ae::VBox(4.0);
    column.Padding(8.0);
    ae::Widget header = ae::HBox(4.0);
    header.Add(Heading("Channels"), ae::Slot::Aligned(AE_ALIGN_FILL, AE_ALIGN_CENTER).Stretch(1.0F));
    ae::Widget add = ae::ToolButton("plus", "Add a channel", "Add");
    add.OnClick(Guard(weak, [](DatabaseEditor& self) { self.EditChannel(-1); }));
    header.Add(add, Centre());
    column.Add(header);

    m_channels.Columns({{"id", "Id", 120.0F, 60.0F, AE_ALIGN_START},
                        {"kind", "Kind", 120.0F, 60.0F, AE_ALIGN_START},
                        {"joint", "Joint", 90.0F, 50.0F, AE_ALIGN_START},
                        {"offsets", "Offsets (s)", 100.0F, 50.0F, AE_ALIGN_START},
                        {"weight", "Weight", 56.0F, 40.0F, AE_ALIGN_START}});
    m_channels.Cells(Guard(weak, [](DatabaseEditor& self, const int row, const int col) -> std::string {
        const auto& channels = self.m_document.Schema().channels;
        if (row < 0 || row >= static_cast<int>(channels.size())) {
            return {};
        }
        const FeatureChannel& channel = channels[static_cast<std::size_t>(row)];
        switch (col) {
        case 0: return channel.id;
        case 1: return std::string(ChannelKindName(channel.kind));
        case 2: return channel.joint;
        case 3: return JoinFloats(channel.offsetsSeconds);
        default: return FormatFloat(channel.weight);
        }
    }));
    m_channels.OnActivate(Guard(weak, [](DatabaseEditor& self, const ae::Event& event) { self.EditChannel(event.row); }));
    m_channels.OnContext(Guard(weak, [weak](DatabaseEditor&, const ae::Event& event) {
        const int row = event.row;
        std::vector<ae::MenuItem> items;
        items.push_back(ae::MenuItem::Item("Edit...", Guard(weak, [row](DatabaseEditor& self) { self.EditChannel(row); }), "", "settings"));
        items.push_back(ae::MenuItem::Item("Duplicate", Guard(weak, [row](DatabaseEditor& self) { self.DuplicateChannel(row); }), "", "copy"));
        items.push_back(ae::MenuItem::Sep());
        items.push_back(ae::MenuItem::Item("Remove", Guard(weak, [row](DatabaseEditor& self) { self.RemoveChannel(row); }), "", "trash"));
        ae::ShowMenu(items, event.x, event.y);
    }));
    column.Add(m_channels, ae::Slot::Fill());

    m_problem = ae::Label("");
    m_problem.Font("small").Color("error");
    column.Add(m_problem);
    return column;
}

std::vector<ae::MenuItem> DatabaseEditor::Menus() {
    const std::weak_ptr<DatabaseEditor> weak = weak_from_this();
    std::vector<ae::MenuItem> menus;
    menus.push_back(ae::MenuItem::Submenu(
        "File", {ae::MenuItem::Item("Save", Guard(weak, [](DatabaseEditor& self) { self.Save(); }), "Ctrl+S", "save"),
                 ae::MenuItem::Item("Build Database", Guard(weak, [](DatabaseEditor& self) { self.StartBuild(); }), "", "play"),
                 ae::MenuItem::Item("Rebuild Anyway", Guard(weak, [](DatabaseEditor& self) { self.StartBuild(true); }), "", "play")}));
    menus.push_back(ae::MenuItem::Submenu(
        "Edit", {ae::MenuItem::Item("Undo", Guard(weak, [](DatabaseEditor& self) {
                     if (self.m_document.Undo()) {
                         self.Changed();
                     }
                 }), "Ctrl+Z", "undo"),
                 ae::MenuItem::Item("Redo", Guard(weak, [](DatabaseEditor& self) {
                     if (self.m_document.Redo()) {
                         self.Changed();
                     }
                 }), "Ctrl+Y", "redo")}));
    menus.push_back(ae::MenuItem::Submenu(
        "Help", {ae::MenuItem::Item("A Pose Database lists the clips to search and the channels that describe a pose.", {}).Disabled(),
                 ae::MenuItem::Item("Pick an animation library for the clips, then Build Database.", {}).Disabled()}));
    return menus;
}

// ------------------------------------------------------------------------------------------------ frame

void DatabaseEditor::Frame() {
    FollowBuild();
    Refresh();
#ifdef __ANDROID__
    if (m_workspacePage == 2) TickPreview();
    else m_ticked = false;
#else
    TickPreview();
#endif
    if (m_document.IsDirty() != m_shownDirty) {
        m_shownDirty = m_document.IsDirty();
        if (m_onDirty) {
            m_onDirty(m_shownDirty);
        }
    }
}

void DatabaseEditor::SetStatus(const std::string& text, const bool problem) {
    if (m_status) {
        m_status.Text(text).Color(problem ? "error" : "dim");
    }
}

void DatabaseEditor::Refresh() {
    const bool building = IsBuilding();
    m_saveButton.Enabled(m_document.IsDirty());
    m_undoButton.Enabled(m_document.CanUndo() && !building);
    m_redoButton.Enabled(m_document.CanRedo() && !building);
    m_buildButton.Text(building ? "Cancel Build" : m_document.IsDirty() ? "Save + Build" : "Build Database").Icon(building ? "stop" : "play");
    if (m_shownRevision == m_revision) {
        if (m_filter != m_shownFilter) {
            m_shownFilter = m_filter;
            RefreshClips();
        }
        return;
    }
    m_shownRevision = m_revision;
    m_shownFilter = m_filter;

    const PoseSchema& schema = m_document.Schema();
    const auto show = [](ae::Widget& input, const std::string& text) {
        if (input && input.GetText() != text) {
            input.Text(text);
        }
    };
    show(m_idField, schema.id);
    show(m_rateField, FormatFloat(schema.sampleRate));
    show(m_rootField, schema.rootJoint);
    show(m_forwardField, FormatFloat(schema.forwardAxis.x) + ", " + FormatFloat(schema.forwardAxis.y) + ", " + FormatFloat(schema.forwardAxis.z));
    show(m_tagsField, JoinStrings(schema.tags));
    m_mirrorAxis.Selected(IndexOf(kMirrorAxisNames.data(), kMirrorAxisNames.size(), m_document.MirrorAxis()));
    show(m_mirrorPairs, JoinPairs(m_document.MirrorPairs()));
    m_quantization.Selected(IndexOf(kQuantizationNames.data(), kQuantizationNames.size(), m_document.Quantization()));
    m_index.Selected(IndexOf(kIndexNames.data(), kIndexNames.size(), m_document.Index()));
    m_problem.Text(m_document.SchemaProblem());
    std::string label = "Choose animation library...";
    if (m_document.AnimationLibrary() != 0U) {
        const std::string path = ae::ResolveGuid(m_document.AnimationLibrary());
        label = path.empty() ? "Library not found" : FileStem(path);
    }
    m_libraryButton.Text(label);
    RefreshClips();
    RefreshStatistics();
    m_channels.Rows(static_cast<int>(schema.channels.size())).Refresh();
}

void DatabaseEditor::RefreshStatistics() {
    if (m_statRows.size() < 6U) {
        return;
    }
    const PoseSchema& schema = m_document.Schema();
    std::uint32_t dimensions = 0U;
    CompiledSchema compiled;
    if (CompilePoseSchema(schema, compiled).IsValid()) {
        dimensions = compiled.dimensions;   // with alignment padding
    } else {
        for (const FeatureChannel& channel : schema.channels) {
            dimensions += ChannelKindDimensions(channel.kind) * static_cast<std::uint32_t>(channel.offsetsSeconds.size());
        }
    }
    std::error_code error;
    const std::filesystem::path output = m_document.OutputPath();
    const bool built = std::filesystem::is_regular_file(output, error);
    const std::uintmax_t bytes = built ? std::filesystem::file_size(output, error) : 0U;
    m_statRows[0].Text("Clips searched: " + std::to_string(m_document.EnabledClipCount()) + " of " + std::to_string(m_document.Clips().size()) +
                       " (" + std::to_string(m_document.BuiltClipCount()) + " with copies)");
    m_statRows[1].Text("Channels: " + std::to_string(schema.channels.size()) + "   Dimensions: " + std::to_string(dimensions) + " of " +
                       std::to_string(kMaximumFeatureDimensions));
    m_statRows[2].Text("Sample rate: " + FormatFloat(schema.sampleRate) + " poses per second");
    m_statRows[3].Text("Tags: " + (schema.tags.empty() ? std::string("none") : JoinStrings(schema.tags)));
    m_statRows[4].Text("Quantization: " + m_document.Quantization() + "   Index: " + m_document.Index());
    m_statRows[5].Text(built ? "Built database: " + PathToUtf8(output.filename()) + ", " + std::to_string(bytes / 1024U) + " KiB"
                             : "Built database: not built yet");
}

void DatabaseEditor::RefreshClips() {
    m_visible.clear();
    std::vector<AssetId> ids;
    const std::string needle = Lower(m_filter);
    const auto& clips = m_document.Clips();
    for (std::size_t i = 0U; i < clips.size(); ++i) {
        if (MatchesClipFilter(clips[i], needle)) {
            m_visible.push_back(static_cast<int>(i));
            ids.push_back(clips[i].clip);
        }
    }
    if (ids != m_visibleIds) {
        m_clipChecks.RetainVisible(ids);
        m_visibleIds = std::move(ids);
        RecreateClipTable();
    }
    m_clips.Rows(static_cast<int>(m_visible.size())).Refresh();
    RefreshSelection();
    m_clipSummary.Text(clips.empty() ? "Choose an animation library to add clips." : std::to_string(m_document.EnabledClipCount()) + " of " + std::to_string(clips.size()) + " clips searched" +
                       (m_visible.size() != clips.size() ? "  -  " + std::to_string(m_visible.size()) + " shown" : ""));
}

// ------------------------------------------------------------------------------------------------ preview

void DatabaseEditor::LoadPreviewClip() {
    m_previewClip.reset();
    m_time = 0.0;
    if (m_previewGuid == 0U) {
        return;
    }
    const std::string path = ae::ResolveGuid(m_previewGuid);
    std::shared_ptr<const PoseClip> clip = path.empty() ? nullptr : LoadPoseClip(path);
    if (clip == nullptr || !clip->Skeletal()) {
        return;
    }
    m_previewClip = std::move(clip);
    // Frame the character from its first pose: its height decides how far the camera stands back.
    float top = 1.0F;
    float bottom = 0.0F;
    for (const Api::PosedJoint& joint : Api::SamplePose(*m_previewClip, 0.0, true)) {
        top = std::max(top, joint.y);
        bottom = std::min(bottom, joint.y);
    }
    const float height = std::max(0.5F, top - bottom);
    m_view.Frame(0.0F, bottom + height * 0.5F, 0.0F, height * 0.62F);
}

void DatabaseEditor::TickPreview() {
    // The clip the preview shows: the first picked row, else the first clip the database searches.
    AssetId wanted = 0U;
    bool looping = false;
    const std::vector<std::size_t> picked = SelectedClips();
    const auto& clips = m_document.Clips();
    if (!picked.empty() && picked.front() < clips.size()) {
        wanted = clips[picked.front()].clip;
        looping = clips[picked.front()].looping;
    } else {
        for (const DocumentClip& clip : clips) {
            if (clip.enabled && !clip.missing) {
                wanted = clip.clip;
                looping = clip.looping;
                break;
            }
        }
    }
    m_previewLooping = looping;
    if (wanted != m_previewGuid) {
        m_previewGuid = wanted;
        LoadPreviewClip();
    }
    const auto now = std::chrono::steady_clock::now();
    const double dt = m_ticked ? std::min(0.25, std::chrono::duration<double>(now - m_lastTick).count()) : 0.0;
    m_lastTick = now;
    m_ticked = true;
    const double duration = m_previewClip ? m_previewClip->Duration() : 0.0;
    if (duration > 0.0) {
        if (m_playing && !m_seeking) {
            m_time += dt;
        }
        m_time = std::fmod(std::max(0.0, m_time), duration);
    } else {
        m_time = 0.0;
    }
    if (m_scrubber && !m_seeking) {
        m_scrubber.Value(duration > 0.0 ? m_time / duration : 0.0);
    }
    if (m_clock) {
        char buffer[64];
        std::snprintf(buffer, sizeof(buffer), "%.2f / %.2f s", m_time, duration);
        m_clock.Text(buffer);
    }
    m_playButton.Icon(m_playing ? "pause" : "play");
    if (m_view) {
        for (const Match& match : m_matches) {
            static_cast<void>(ClipOfAsset(match.clip));
        }
        std::vector<AeViewBone> bones;
        if (m_bonesBox.IsChecked()) {
            bones = PreviewBones();
            const auto ghosts = GhostBones();
            bones.insert(bones.end(), ghosts.begin(), ghosts.end());
        }
        m_view.SetBones(bones);
        m_view.SetLines(m_view.SupportsLines() && m_trajectoryBox.IsChecked() ? PreviewLines()
                                                                           : std::vector<AeViewLine>{});
    }
}

std::vector<AeViewBone> DatabaseEditor::PreviewBones() const {
    if (!m_previewClip) {
        return {};
    }
    return PoseBones(*m_previewClip, m_time, m_previewLooping, 0.0F, 0);
}

std::vector<AeViewLine> DatabaseEditor::PreviewLines() const {
    const auto& schema = m_document.Schema();
    std::vector<AeViewLine> lines;
    if (m_previewClip) lines = PreviewTrajectory(*m_previewClip, schema, m_time, m_previewLooping);
    for (std::size_t i = 0U; i < m_matches.size(); ++i) {
        const auto& match = m_matches[i];
        const auto found = m_ghostClips.find(match.clip);
        if (found == m_ghostClips.end() || found->second == nullptr) continue;
        const auto ghost = PreviewTrajectory(*found->second, schema, match.time, match.looping,
                                               kGhostSpacing * static_cast<float>(i + 1U));
        if (lines.size() + ghost.size() > 16384U) break;
        lines.insert(lines.end(), ghost.begin(), ghost.end());
    }
    return lines;
}

std::vector<AeViewBone> DatabaseEditor::PoseBones(const PoseClip& clip, const double time, const bool looping, const float offsetX,
                                                  const int look) const {
    std::vector<AeViewBone> bones;
    const std::vector<Api::PosedJoint> pose = Api::SamplePose(clip, time, looping);
    if (pose.empty()) {
        return bones;
    }
    // The character stays where it is: the root's ground position is taken out, so it plays in place.
    float originX = 0.0F;
    float originZ = 0.0F;
    for (const Api::PosedJoint& joint : pose) {
        if (joint.parent < 0) {
            originX = joint.x;
            originZ = joint.z;
            break;
        }
    }
    // Joints the schema reads are drawn in the accent colour, so what the search sees can be told at a glance.
    std::vector<std::string> used;
    for (const FeatureChannel& channel : m_document.Schema().channels) {
        if (!channel.joint.empty()) {
            used.push_back(channel.joint);
        }
    }
    bones.reserve(pose.size());
    for (std::size_t i = 0U; i < pose.size(); ++i) {
        const Api::PosedJoint& joint = pose[i];
        if (joint.parent < 0 || static_cast<std::size_t>(joint.parent) >= pose.size()) {
            continue;
        }
        const Api::PosedJoint& parent = pose[static_cast<std::size_t>(joint.parent)];
        AeViewBone bone{};
        bone.head[0] = parent.x - originX + offsetX;
        bone.head[1] = parent.y;
        bone.head[2] = parent.z - originZ;
        bone.tail[0] = joint.x - originX + offsetX;
        bone.tail[1] = joint.y;
        bone.tail[2] = joint.z - originZ;
        bone.hasColor = 1;
        if (look == 0) {
            const bool read = std::ranges::find(used, clip.Bones()[i].name) != used.end();
            bone.color[0] = read ? 1.0F : 0.38F;
            bone.color[1] = read ? 0.70F : 0.64F;
            bone.color[2] = read ? 0.20F : 0.96F;
        } else if (look == 1) {
            bone.color[0] = 0.55F;
            bone.color[1] = 0.58F;
            bone.color[2] = 0.66F;
        } else {
            bone.color[0] = 0.30F;
            bone.color[1] = 0.85F;
            bone.color[2] = 0.45F;
        }
        bones.push_back(bone);
    }
    return bones;
}

// ------------------------------------------------------------------------------------------------ search

namespace {
std::string Fixed(const double value, const int decimals) {
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%.*f", decimals, value);
    return buffer;
}
constexpr std::size_t kMaximumMatches = 8U;
/// Seconds either side of the query in its own clip that count as "the same pose", so it is not its own best match.
constexpr double kQueryNeighborhood = 0.2;
} // namespace

ae::Widget DatabaseEditor::BuildSearchPane() {
    const std::weak_ptr<DatabaseEditor> weak = weak_from_this();
    ae::Widget column = ae::VBox(4.0);
    column.Padding(8.0);
    ae::Widget header = ae::HBox(6.0);
    header.Add(Heading("Similar poses"), ae::Slot::Aligned(AE_ALIGN_FILL, AE_ALIGN_CENTER).Stretch(1.0F));
    ae::Widget find = ae::ToolButton("search", "Find the poses of the built database that look most like the previewed one", "Find similar");
    find.OnClick(Guard(weak, [](DatabaseEditor& self) { self.FindSimilar(); }));
    header.Add(find, Centre());
    column.Add(header);
#ifdef __ANDROID__
    m_searchSummary = Dim("Pause on a pose in Preview, then Find similar here.", "small");
#else
    m_searchSummary = Dim("Pause the preview on a pose, then Find similar. The matches stand beside it as ghosts.", "small");
#endif
    column.Add(m_searchSummary);

    m_matchTable.Columns({{"rank", "#", 30.0F, 24.0F, AE_ALIGN_START},
                          {"clip", "Clip", 180.0F, 80.0F, AE_ALIGN_START},
                          {"time", "Time (s)", 80.0F, 50.0F, AE_ALIGN_START},
                          {"cost", "Cost", 90.0F, 50.0F, AE_ALIGN_START}});
    m_matchTable.Cells(Guard(weak, [](DatabaseEditor& self, const int row, const int col) -> std::string {
        if (row < 0 || row >= static_cast<int>(self.m_matches.size())) {
            return {};
        }
        const Match& match = self.m_matches[static_cast<std::size_t>(row)];
        switch (col) {
        case 0: return std::to_string(row + 1);
        case 1: return match.clipName;
        case 2: return Fixed(match.time, 3);
        default: return Fixed(match.cost, 3);
        }
    }));
    column.Add(m_matchTable, ae::Slot::Fill());
    return column;
}

std::shared_ptr<const PoseDatabase> DatabaseEditor::BuiltDatabase(std::string& problem) {
    const std::filesystem::path output = m_document.OutputPath();
    std::error_code error;
    const auto stamp = std::filesystem::last_write_time(output, error);
    if (error) {
        problem = "Build the database first.";
        return nullptr;
    }
    if (m_built == nullptr || stamp != m_builtStamp) {
        PoseDatabase loaded;
        const DatabaseResult read = PoseDatabase::Load(output, loaded);
        if (!read.IsOk()) {
            problem = "The built database cannot be read: " + read.message;
            return nullptr;
        }
        m_built = std::make_shared<const PoseDatabase>(std::move(loaded));
        m_builtStamp = stamp;
    }
    return m_built;
}

std::shared_ptr<const PoseClip> DatabaseEditor::ClipOfAsset(const AssetId clip) {
    const auto found = m_ghostClips.find(clip);
    if (found != m_ghostClips.end()) {
        return found->second;
    }
    const std::string path = ae::ResolveGuid(clip);
    std::shared_ptr<const PoseClip> loaded = path.empty() ? nullptr : LoadPoseClip(path);
    if (loaded != nullptr && !loaded->Skeletal()) {
        loaded = nullptr;
    }
    m_ghostClips[clip] = loaded;
    return loaded;
}

void DatabaseEditor::FindSimilar() {
    m_matches.clear();
    m_matchTable.Rows(0).Refresh();
    std::string problem;
    const std::shared_ptr<const PoseDatabase> database = BuiltDatabase(problem);
    if (database == nullptr) {
        m_searchSummary.Text(problem);
        return;
    }
    // The query is the database's own row nearest the previewed pose: the same clip, the same time.
    std::string queryName;
    for (const DocumentClip& clip : m_document.Clips()) {
        if (clip.clip == m_previewGuid) {
            queryName = MakeBuiltClipId(clip.name, clip.clip);
        }
    }
    const auto& dbClips = database->Clips();
    const auto queryClip = std::ranges::find_if(dbClips, [&](const DatabaseClip& c) { return c.id == queryName; });
    if (m_previewGuid == 0U || queryClip == dbClips.end()) {
        m_searchSummary.Text("The previewed clip is not in the built database. Switch it on and build again.");
        return;
    }
    const std::uint32_t clipIndex = static_cast<std::uint32_t>(queryClip - dbClips.begin());
    std::int64_t queryRow = -1;
    double bestGap = 1.0e30;
    for (std::uint32_t row = 0U; row < database->SampleCount(); ++row) {
        const DatabaseSample sample = database->Sample(row);
        const double gap = std::abs(static_cast<double>(sample.time) - m_time);
        if (sample.clip == clipIndex && gap < bestGap) {
            bestGap = gap;
            queryRow = row;
        }
    }
    if (queryRow < 0) {
        m_searchSummary.Text("The previewed clip has no poses in the built database.");
        return;
    }
    std::vector<float> features(database->Dimensions());
    if (!database->ReadRow(static_cast<std::uint32_t>(queryRow), features)) {
        m_searchSummary.Text("The query pose cannot be read.");
        return;
    }
    SearchQuery query;
    query.features = features;
    query.k = 32U;
    query.normalized = true;
    std::vector<SearchHit> hits(query.k);
    const SearchOutcome outcome = SearchPoseDatabase(*database, query, hits);
    if (!outcome.IsOk()) {
        m_searchSummary.Text("The search failed: " + outcome.message);
        return;
    }
    const double queryTime = static_cast<double>(database->Sample(static_cast<std::uint32_t>(queryRow)).time);
    for (std::uint32_t i = 0U; i < outcome.found && m_matches.size() < kMaximumMatches; ++i) {
        const DatabaseSample sample = database->Sample(hits[i].row);
        if (sample.clip == clipIndex && std::abs(static_cast<double>(sample.time) - queryTime) < kQueryNeighborhood) {
            continue; // the pose itself, or the frames around it
        }
        const DatabaseClip& clip = dbClips[sample.clip];
        const std::optional<AssetId> guid = ParseBuiltClipId(clip.id);
        if (!guid) {
            continue;
        }
        Match match;
        match.row = hits[i].row;
        match.clipName = clip.id.substr(0U, clip.id.rfind('@'));
        match.clip = *guid;
        match.looping = clip.looping;
        match.time = static_cast<double>(sample.time);
        match.cost = hits[i].distance;
        m_matches.push_back(std::move(match));
    }
    m_matchTable.Rows(static_cast<int>(m_matches.size())).Refresh();
    char text[160];
    std::snprintf(text, sizeof(text), "%zu matches for %.2f s of this clip, searched among %u poses.", m_matches.size(), queryTime,
                  database->SampleCount());
    m_searchSummary.Text(text);
    // Make room for the ghosts in the view.
    if (!m_matches.empty()) {
        const float span = kGhostSpacing * static_cast<float>(m_matches.size());
        m_view.Frame(span * 0.5F, 0.9F, 0.0F, std::max(1.4F, span * 0.62F));
    }
}

std::vector<AeViewBone> DatabaseEditor::GhostBones() const {
    std::vector<AeViewBone> bones;
    const std::vector<int> picked = m_matchTable.Selection();
    for (std::size_t i = 0U; i < m_matches.size(); ++i) {
        const Match& match = m_matches[i];
        const auto found = m_ghostClips.find(match.clip);
        if (found == m_ghostClips.end() || found->second == nullptr) {
            continue;
        }
        const bool isPicked = std::ranges::find(picked, static_cast<int>(i)) != picked.end();
        const std::vector<AeViewBone> ghost = PoseBones(*found->second, match.time, match.looping,
                                                        kGhostSpacing * static_cast<float>(i + 1U), isPicked ? 2 : 1);
        bones.insert(bones.end(), ghost.begin(), ghost.end());
    }
    return bones;
}

// ------------------------------------------------------------------------------------------------ actions

void DatabaseEditor::Save() {
    const DocumentResult result = m_document.Save();
    Changed();
    SetStatus(result.IsOk() ? "Saved." : result.message, !result.IsOk());
}

void DatabaseEditor::StartBuild(const bool force) try {
    if (IsBuilding()) {
        return;
    }
    Api::BuildRequest plan;
    const DocumentResult prepared = m_document.PrepareBuild(plan);
    if (!prepared.IsOk()) {
        SetStatus(prepared.message, true);
        return;
    }
    if (m_document.IsDirty()) {
        Save();
        if (m_document.IsDirty()) return;
    }
    plan.skipIfCurrent = !force;
    m_job.build = Api::StartBuild(std::move(plan));
    if (!m_job.build) {
        SetStatus("The build could not be started.", true);
        return;
    }
    SetStatus("Building...");
} catch (const std::bad_alloc&) {
    SetStatus("There is not enough memory to prepare this build.", true);
} catch (const std::exception&) {
    SetStatus("Could not prepare the database build. Check the clip files and try again.", true);
}

void DatabaseEditor::CancelBuild() {
    if (IsBuilding()) {
        m_job.build->Cancel();
        SetStatus("Cancelling...");
    }
}

void DatabaseEditor::FollowBuild() {
    m_progress.Visible(IsBuilding());
    m_progressText.Visible(IsBuilding());
    if (!IsBuilding()) {
        return;
    }
    const Api::BuildProgress progress = m_job.build->Progress();
    m_progress.Value(progress.clipsTotal == 0U ? 0.0 : static_cast<double>(progress.clipsDone) / static_cast<double>(progress.clipsTotal));
    m_progressText.Text(std::to_string(progress.clipsDone) + " / " + std::to_string(progress.clipsTotal) + " clips");
    if (!m_job.build->IsFinished()) {
        return;
    }
    Api::BuildReport report;
    bool taken = false;
    try {
        taken = m_job.build->Finish(report);
    } catch (const std::exception&) {
        m_job.build.reset();
        SetStatus("Could not finish the database build. Check free storage and try again.", true);
        return;
    }
    m_job.build.reset();
    m_progressText.Text("");
    if (!taken) {
        SetStatus("The build produced nothing.", true);
        return;
    }
    if (!report.ok) {
        SetStatus(report.message.empty() ? "The build failed." : report.message, true);
        return;
    }
    if (report.upToDate) {
        SetStatus("Already up to date: the database was made from these exact clips and settings. Use File > Rebuild Anyway to build again.");
        return;
    }
    const std::string summary = std::to_string(report.poses) + " poses, " + std::to_string(report.dimensions) + " dimensions, written to " +
                                PathToUtf8(m_document.OutputPath().filename());
    Changed();
    // The graph nodes of the running editor use the database just built.
    try {
        static_cast<void>(LoadProjectDatabases());
    } catch (const std::exception&) {
        SetStatus("Database saved, but it could not be reloaded for preview.", true);
        return;
    }
    SetStatus("Built: " + summary + ".");
    m_buildSummary.Text("Last build: " + summary +
                        (report.droppedSamples != 0U ? ", " + std::to_string(report.droppedSamples) + " left out at clip ends" : ""));
}

void DatabaseEditor::RequestClose(std::function<void()> onClosed) {
    if (m_closeAsked) {
        return;
    }
    if (!m_document.IsDirty() && !IsBuilding()) {
        onClosed();
        return;
    }
    m_closeAsked = true;
    m_onClosed = std::move(onClosed);
    const std::weak_ptr<DatabaseEditor> weak = weak_from_this();
    ae::Widget content = ae::Label(IsBuilding() ? "A build is running. Closing cancels it." : "This database has unsaved changes.");
    content.Padding(8.0);
    std::vector<ae::DialogButton> buttons;
    buttons.push_back({"Cancel", false, Guard(weak, [](DatabaseEditor& self) { self.m_closeAsked = false; })});
    buttons.push_back({"Don't Save", false, Guard(weak, [](DatabaseEditor& self) {
                           self.m_closeAsked = false;
                           self.CancelBuild();
                           if (self.m_onClosed) {
                               self.m_onClosed();
                           }
                       })});
    if (m_document.IsDirty()) {
        buttons.push_back({"Save", true, Guard(weak, [](DatabaseEditor& self) {
                               self.m_closeAsked = false;
                               self.Save();
                               if (!self.m_document.IsDirty()) {
                                   self.CancelBuild();
                                   if (self.m_onClosed) {
                                       self.m_onClosed();
                                   }
                               }
                           })});
    }
    ae::ShowDialog("Close Pose Database", content, std::move(buttons), 420.0F);
}

void DatabaseEditor::ShowLibraryMenu() {
    const std::weak_ptr<DatabaseEditor> weak = weak_from_this();
    std::vector<ae::MenuItem> items;
    const std::string root = ae::ContentRoot();
    for (const ae::ProjectFile& file : ae::ListAssets(AE_ASSET_KIND_ANIMATION_LIBRARY)) {
        const std::uint64_t guid = file.guid;
        const std::string absolute = root + "/" + file.path;
        items.push_back(ae::MenuItem::Item(file.path, Guard(weak, [guid, absolute](DatabaseEditor& self) {
                                               const DocumentResult result =
                                                   self.m_document.SetAnimationLibrary(guid, PathFromUtf8(absolute));
                                               self.Changed();
                                               self.SetStatus(result.IsOk() ? "Animation library set." : result.message, !result.IsOk());
                                           }),
                                           "", "anim_library"));
    }
    if (items.empty()) {
        items.push_back(ae::MenuItem::Item("No Animation Library in the project. Create one from + Add > Animation.", {}).Disabled());
    }
    ae::ShowSearchMenu(items, m_libraryButton, "Search animation libraries");
}

std::vector<std::size_t> DatabaseEditor::SelectedClips() const {
    std::vector<std::size_t> out;
    if (m_clipChecks.IsActive()) {
        for (std::size_t row = 0; row < m_visibleIds.size(); ++row) {
            if (m_clipChecks.Contains(m_visibleIds[row])) {
                out.push_back(static_cast<std::size_t>(m_visible[row]));
            }
        }
        return out;
    }
    for (const int row : m_clips.Selection()) {
        if (row >= 0 && row < static_cast<int>(m_visible.size())) {
            out.push_back(static_cast<std::size_t>(m_visible[static_cast<std::size_t>(row)]));
        }
    }
    return out;
}

void DatabaseEditor::RefreshSelection() {
    const auto selection = SelectedClips();
    m_selectAll.Enabled(!m_visibleIds.empty()).Checked(m_clipChecks.All(m_visibleIds));
    m_editTags.Enabled(!selection.empty());
    m_clipActions.Enabled(!m_visible.empty() || !m_document.Clips().empty());
    if (selection.empty()) {
        m_selectionLabel.Text("Check clips to tag them.");
    } else if (selection.size() == 1) {
        const auto& clip = m_document.Clips()[selection.front()];
        m_selectionLabel.Text(clip.name + "  ·  " + (clip.tags.empty() ? "No tags" : JoinStrings(clip.tags)));
    } else {
        m_selectionLabel.Text(std::to_string(selection.size()) + (m_clipChecks.IsActive() ? " clips checked" : " clips selected"));
    }
}

void DatabaseEditor::ToggleSelected(const bool loop) {
    const std::vector<std::size_t> picked = SelectedClips();
    const std::vector<DocumentClip> clips = m_document.Clips();   // the edits below change the document's own list
    if (picked.empty() || picked.front() >= clips.size()) {
        SetStatus("Pick one or more clips first.", true);
        return;
    }
    const bool value = loop ? !clips[picked.front()].looping : !clips[picked.front()].enabled;
    for (const std::size_t index : picked) {
        if (index < clips.size()) {
            (void)(loop ? m_document.SetClipLooping(clips[index].clip, value) : m_document.SetClipEnabled(clips[index].clip, value));
        }
    }
    Changed();
}

void DatabaseEditor::ToggleMirror(const std::vector<std::size_t>& picked) {
    const std::vector<DocumentClip> clips = m_document.Clips();   // the edits below change the document's own list
    if (picked.empty() || picked.front() >= clips.size()) {
        SetStatus("Pick one or more clips first.", true);
        return;
    }
    const bool value = !clips[picked.front()].mirrored;
    for (const std::size_t index : picked) {
        if (index < clips.size()) {
            (void)m_document.SetClipMirrored(clips[index].clip, value);
        }
    }
    if (value && m_document.MirrorPairs().empty()) {
        SetStatus("Mirror is on, but no joint pairs are set: add them under Database Details > Mirror before building.", true);
    }
    Changed();
}

void DatabaseEditor::CommitMirror(const std::string& axis, const std::string& pairsText) {
    std::vector<std::pair<std::string, std::string>> pairs;
    if (!ParsePairs(pairsText, pairs)) {
        SetStatus("Joint pairs read as Left=Right, Left=Right.", true);
        m_shownRevision = 0U;
        return;
    }
    const std::string problem = m_document.SetMirror(axis, std::move(pairs));
    if (!problem.empty()) {
        SetStatus(problem, true);
        m_shownRevision = 0U;
        return;
    }
    Changed();
}

void DatabaseEditor::EditRequirements(std::vector<std::size_t> clips) {
    const auto& all = m_document.Clips();
    std::erase_if(clips, [&all](const std::size_t i) { return i >= all.size(); });
    if (clips.empty()) {
        SetStatus("Pick one or more clips first.", true);
        return;
    }
    std::vector<AssetId> guids;
    guids.reserve(clips.size());
    for (const std::size_t index : clips) {
        guids.push_back(all[index].clip);
    }
    ae::Widget content = ae::VBox(6.0);
    content.Padding(8.0);
    content.Add(Dim("What must hold around the character for these clips to play, separated by commas: a graph number and its range, "
                    "like env.wallDistance=0.2..1.0 or sliding=1. Empty means anywhere."));
    const ae::Widget input = ae::TextInput(JoinStrings(all[clips.front()].requirements), "env.wallDistance=0.2..1.0");
    content.Add(input);
    const std::weak_ptr<DatabaseEditor> weak = weak_from_this();
    ae::ShowDialog(clips.size() == 1U ? "Needs of " + all[clips.front()].name : "Needs of " + std::to_string(clips.size()) + " clips", content,
                   {{"Cancel", false, {}},
                    {"OK", true, Guard(weak, [guids, input](DatabaseEditor& self) {
                         const std::vector<std::string> requirements = SplitList(input.GetText());
                         if (requirements.size() > kMaximumRuleRequirements) {
                             self.SetStatus("A clip takes at most " + std::to_string(kMaximumRuleRequirements) + " requirements.", true);
                             return;
                         }
                         for (const std::string& requirement : requirements) {
                             if (const std::string problem = ParseRequirement(requirement).problem; !problem.empty()) {
                                 self.SetStatus("\"" + requirement + "\": " + problem, true);
                                 return;
                             }
                         }
                         for (const AssetId guid : guids) {
                             (void)self.m_document.SetClipRequirements(guid, requirements);
                         }
                         self.Changed();
                     })}},
                   520.0F);
}

void DatabaseEditor::EditSpeeds(std::vector<std::size_t> clips) {
    const auto& all = m_document.Clips();
    std::erase_if(clips, [&all](const std::size_t i) { return i >= all.size(); });
    if (clips.empty()) {
        SetStatus("Pick one or more clips first.", true);
        return;
    }
    std::vector<AssetId> guids;
    guids.reserve(clips.size());
    for (const std::size_t index : clips) {
        guids.push_back(all[index].clip);
    }
    ae::Widget content = ae::VBox(6.0);
    content.Padding(8.0);
    content.Add(Dim("Speeds to build copies at, separated by commas (for example 0.5, 2). Empty means none."));
    const ae::Widget input = ae::TextInput(JoinFloats(all[clips.front()].timeWarps), "0.5, 2");
    content.Add(input);
    const std::weak_ptr<DatabaseEditor> weak = weak_from_this();
    ae::ShowDialog(clips.size() == 1U ? "Speeds of " + all[clips.front()].name : "Speeds of " + std::to_string(clips.size()) + " clips", content,
                   {{"Cancel", false, {}},
                    {"OK", true, Guard(weak, [guids, input](DatabaseEditor& self) {
                         std::vector<float> warps;
                         for (const std::string& part : SplitList(input.GetText())) {
                             float value = 0.0F;
                             if (!ParseFloat(part, value)) {
                                 self.SetStatus("\"" + part + "\" is not a speed.", true);
                                 return;
                             }
                             warps.push_back(value);
                         }
                         if (const std::string problem = TimeWarpsProblem(warps); !problem.empty()) {
                             self.SetStatus(problem, true);
                             return;
                         }
                         for (const AssetId guid : guids) {
                             (void)self.m_document.SetClipTimeWarps(guid, warps);
                         }
                         self.Changed();
                     })}},
                   360.0F);
}

void DatabaseEditor::ShowClipMenu(const float x, const float y, const bool anchored) {
    const std::vector<std::size_t> picked = SelectedClips();
    if (picked.empty() && !anchored) {
        return;
    }
    const std::weak_ptr<DatabaseEditor> weak = weak_from_this();
    const auto apply = [weak, picked](std::function<void(PoseDatabaseDocument&, const DocumentClip&)> change) {
        return Guard(weak, [picked, change = std::move(change)](DatabaseEditor& self) {
            const std::vector<DocumentClip> clips = self.m_document.Clips();   // the edits below change the document's own list
            for (const std::size_t index : picked) {
                if (index < clips.size()) {
                    change(self.m_document, clips[index]);
                }
            }
            self.Changed();
        });
    };
    std::vector<ae::MenuItem> items;
    if (!picked.empty()) {
        items.push_back(ae::MenuItem::Item("Search these clips", apply([](PoseDatabaseDocument& d, const DocumentClip& c) { (void)d.SetClipEnabled(c.clip, true); })));
        items.push_back(ae::MenuItem::Item("Skip these clips", apply([](PoseDatabaseDocument& d, const DocumentClip& c) { (void)d.SetClipEnabled(c.clip, false); })));
        items.push_back(ae::MenuItem::Sep());
        items.push_back(ae::MenuItem::Item("Mark as looping", apply([](PoseDatabaseDocument& d, const DocumentClip& c) { (void)d.SetClipLooping(c.clip, true); })));
        items.push_back(ae::MenuItem::Item("Mark as not looping", apply([](PoseDatabaseDocument& d, const DocumentClip& c) { (void)d.SetClipLooping(c.clip, false); })));
        items.push_back(ae::MenuItem::Sep());
        items.push_back(ae::MenuItem::Item("Build mirrored copy", apply([](PoseDatabaseDocument& d, const DocumentClip& c) { (void)d.SetClipMirrored(c.clip, true); })));
        items.push_back(ae::MenuItem::Item("No mirrored copy", apply([](PoseDatabaseDocument& d, const DocumentClip& c) { (void)d.SetClipMirrored(c.clip, false); })));
        items.push_back(ae::MenuItem::Item("Speeds...", Guard(weak, [picked](DatabaseEditor& self) { self.EditSpeeds(picked); })));
        items.push_back(ae::MenuItem::Item("Needs...", Guard(weak, [picked](DatabaseEditor& self) { self.EditRequirements(picked); })));
        items.push_back(ae::MenuItem::Sep());
        items.push_back(ae::MenuItem::Item("Tags...", Guard(weak, [picked](DatabaseEditor& self) { self.EditTags(picked); })));
    }
    if (anchored) {
        if (!items.empty()) items.push_back(ae::MenuItem::Sep());
        items.push_back(ae::MenuItem::Item("Include entire library in build", Guard(weak, [](DatabaseEditor& self) {
            if (self.m_document.SetAllClipsEnabled(true)) self.Changed();
        })));
        items.push_back(ae::MenuItem::Item("Exclude entire library from build", Guard(weak, [](DatabaseEditor& self) {
            if (self.m_document.SetAllClipsEnabled(false)) self.Changed();
        })));
        ae::ShowSearchMenu(items, m_clipActions, "Choose a clip action");
        return;
    }
    ae::ShowMenu(items, x, y);
}

void DatabaseEditor::EditTags(std::vector<std::size_t> clips) {
    const auto& all = m_document.Clips();
    std::erase_if(clips, [&all](const std::size_t i) { return i >= all.size(); });
    if (clips.empty()) {
        SetStatus("Pick one or more clips first.", true);
        return;
    }
    const auto names = m_document.Schema().tags;
    if (names.empty()) {
        ShowWorkspacePage(1);
        SetStatus("Define tag names in Details → Tags, then return to Clips.");
        return;
    }
    const bool batch = clips.size() > 1;
    const auto weak = weak_from_this();
    auto controls = std::make_shared<std::vector<ae::Widget>>();
    std::vector<AssetId> guids;
    for (auto i : clips) guids.push_back(all[i].clip);

    auto content = ae::VBox(6.0);
    content.Padding(8);
    content.Add(Dim(batch ? "Keep leaves each clip’s existing tag unchanged." : "Checked tags will be assigned to this clip."));
    auto list = ae::VBox(4.0);
    for (const auto& name : names) {
        const auto count = std::ranges::count_if(clips, [&](const auto i) {
            return std::ranges::find(all[i].tags, name) != all[i].tags.end();
        });
        if (batch) {
            auto row = ae::HBox(6);
            row.Add(ae::Label(name + " (" + std::to_string(count) + "/" + std::to_string(clips.size()) + ")"), ae::Slot::Fill());
            auto action = ae::Combo({"Keep", "Add to all", "Remove from all"}, 0);
            controls->push_back(action);
            row.Add(action, Centre());
            list.Add(row);
        } else {
            auto box = ae::CheckBox(name, count != 0);
            box.MinHeight(36);
            controls->push_back(box);
            list.Add(box);
        }
    }
    auto scroll = ae::Scroll();
    scroll.FixedHeight(static_cast<double>(std::min<std::size_t>(names.size(), 5U)) * 42.0);
    content.Add(scroll.Add(list));
    const auto title = batch ? "Edit tags · " + std::to_string(clips.size()) + " clips" : "Edit tags · " + all[clips.front()].name;
    ae::ShowDialog(title, content, {{"Cancel", false, {}},
        {"Apply", true, Guard(weak, [guids, names, controls, batch](DatabaseEditor& self) {
            std::vector<std::string> add, remove;
            for (std::size_t i = 0; i < names.size(); ++i) {
                const auto& control = (*controls)[i];
                const int action = batch ? control.SelectedIndex() : control.IsChecked() ? 1 : 2;
                if (action == 1) add.push_back(names[i]);
                else if (action == 2) remove.push_back(names[i]);
            }
            if (!self.m_document.UpdateClipTags(guids, add, remove)) {
                self.SetStatus("The clips or tags changed. Select the clips again; nothing was applied.", true);
                return;
            }
            self.Changed();
            self.SetStatus(self.m_document.IsDirty() ? "Tags applied. Save + Build to update the search database." : "No tag changes.");
        })}}, 360.0F);
}

namespace {

/// Where a channel stands among the groups: the id of its group ("" for none) and that group's weight.
std::string GroupOf(const PoseSchema& schema, const std::string& channelId, float& weight) {
    for (const ChannelGroup& group : schema.groups) {
        if (std::find(group.channels.begin(), group.channels.end(), channelId) != group.channels.end()) {
            weight = group.weight;
            return group.id;
        }
    }
    return {};
}

/// Takes `channelId` out of every group, dropping a group that is left empty.
void LeaveGroups(PoseSchema& schema, const std::string& channelId) {
    for (ChannelGroup& group : schema.groups) {
        group.channels.erase(std::remove(group.channels.begin(), group.channels.end(), channelId), group.channels.end());
    }
    schema.groups.erase(std::remove_if(schema.groups.begin(), schema.groups.end(), [](const ChannelGroup& g) { return g.channels.empty(); }),
                        schema.groups.end());
}

/// Puts `channelId` in the group `groupId` (made when it is new) with the given weight; "" leaves it in none.
void JoinGroup(PoseSchema& schema, const std::string& channelId, const std::string& groupId, const float weight) {
    LeaveGroups(schema, channelId);
    if (groupId.empty()) {
        return;
    }
    auto found = std::find_if(schema.groups.begin(), schema.groups.end(), [&](const ChannelGroup& g) { return g.id == groupId; });
    if (found == schema.groups.end()) {
        schema.groups.push_back(ChannelGroup{groupId, weight, {}});
        found = schema.groups.end() - 1;
    }
    found->weight = weight;
    found->channels.push_back(channelId);
}

} // namespace

void DatabaseEditor::EditChannel(const int index) {
    const auto& channels = m_document.Schema().channels;
    const bool isNew = index < 0 || index >= static_cast<int>(channels.size());
    FeatureChannel channel;
    if (isNew) {
        channel.id = "channel" + std::to_string(channels.size() + 1U);
    } else {
        channel = channels[static_cast<std::size_t>(index)];
    }
    std::vector<std::string> kindNames;
    int kindSelected = 0;
    for (std::size_t i = 0U; i < kChannelKinds.size(); ++i) {
        kindNames.emplace_back(ChannelKindName(kChannelKinds[i]));
        if (kChannelKinds[i] == channel.kind) {
            kindSelected = static_cast<int>(i);
        }
    }
    const ae::Widget id = ae::TextInput(channel.id, "Channel id");
    const ae::Widget kind = ae::Combo(kindNames, kindSelected);
    const ae::Widget joint = ae::TextInput(channel.joint, "Joint (position, velocity and distance channels)");
    const ae::Widget otherJoint = ae::TextInput(channel.otherJoint, "Second joint (distance channels)");
    const ae::Widget height = ae::TextInput(channel.height > 0.0F ? FormatFloat(channel.height) : std::string{}, "Metres (foot contact)");
    const ae::Widget signal = ae::TextInput(channel.signal, "Marker id or curve name");
    const ae::Widget horizon = ae::TextInput(channel.horizon > 0.0F ? FormatFloat(channel.horizon) : std::string{}, "Seconds (time to marker)");
    const ae::Widget offsets = ae::TextInput(JoinFloats(channel.offsetsSeconds), "Seconds, comma separated");
    const ae::Widget weight = ae::TextInput(FormatFloat(channel.weight), "Weight");
    float currentGroupWeight = 1.0F;
    const std::string currentGroup = isNew ? std::string{} : GroupOf(m_document.Schema(), channel.id, currentGroupWeight);
    const std::string originalId = channel.id;
    const ae::Widget group = ae::TextInput(currentGroup, "Group id (optional)");
    const ae::Widget groupWeight = ae::TextInput(FormatFloat(currentGroupWeight), "Group weight");
    const ae::Widget alignTo = ae::TextInput(channel.alignTo > 1U ? std::to_string(channel.alignTo) : std::string{}, "1, 2, 4, 8 or 16 (optional)");
    ae::Widget form = ae::VBox(6.0);
    form.Padding(8.0);
    form.Add(Row("Id", id));
    form.Add(Row("Kind", kind, "What the channel measures"));
    form.Add(Row("Joint", joint, "Every kind except root velocity, trajectory, facing angle and clip time reads a joint"));
    form.Add(Row("Other joint", otherJoint, "Only joint distance: the joint it measures to"));
    form.Add(Row("Height", height, "Only foot contact: how far above its lowest point the foot stops counting as on the ground"));
    form.Add(Row("Signal", signal, "Time to marker: the clip marker (animation event) to count down to. Curve value: the clip curve to read"));
    form.Add(Row("Horizon", horizon, "Only time to marker: how far ahead it looks, in seconds; a marker further away reads as 1"));
    form.Add(Row("Offsets", offsets, "When to read it: 0 is now, negative is the past"));
    form.Add(Row("Weight", weight, "How much it counts in a distance, relative to the others"));
    form.Add(Row("Group", group, "Channels with the same group id share its weight, which multiplies each channel's own"));
    form.Add(Row("Group weight", groupWeight, "The shared weight of the whole group (it is the same for every channel in it)"));
    form.Add(Row("Align to", alignTo, "The channel starts on a dimension that is a multiple of this; zero dimensions fill the gap"));
    const std::weak_ptr<DatabaseEditor> weak = weak_from_this();
    ae::ShowDialog(isNew ? "Add Channel" : "Edit Channel", form,
                   {{"Cancel", false, {}},
                    {isNew ? "Add" : "Apply", true, Guard(weak, [index, isNew, id, kind, joint, otherJoint, height, signal, horizon, offsets, weight, group, groupWeight, alignTo, originalId](DatabaseEditor& self) {
                         FeatureChannel edited;
                         float alignValue = 1.0F;
                         edited.id = Trim(id.GetText());
                         edited.kind = kChannelKinds[static_cast<std::size_t>(std::clamp(kind.SelectedIndex(), 0, static_cast<int>(kChannelKinds.size()) - 1))];
                         edited.joint = ChannelKindUsesJoint(edited.kind) ? Trim(joint.GetText()) : std::string{};
                         edited.otherJoint = ChannelKindUsesOtherJoint(edited.kind) ? Trim(otherJoint.GetText()) : std::string{};
                         if (edited.kind == ChannelKind::FootContact && !ParseFloat(height.GetText(), edited.height)) {
                             edited.height = 0.0F;   // the schema says a contact channel needs one
                         }
                         edited.signal = ChannelKindUsesSignal(edited.kind) ? Trim(signal.GetText()) : std::string{};
                         if (edited.kind == ChannelKind::TimeToMarker && !ParseFloat(horizon.GetText(), edited.horizon)) {
                             edited.horizon = 0.0F;   // the schema says a marker channel needs one
                         }
                         edited.offsetsSeconds.clear();
                         for (const std::string& item : SplitList(offsets.GetText())) {
                             float value = 0.0F;
                             if (ParseFloat(item, value)) {
                                 edited.offsetsSeconds.push_back(value);
                             }
                         }
                         if (edited.offsetsSeconds.empty()) {
                             edited.offsetsSeconds.push_back(0.0F);
                         }
                         if (!ParseFloat(weight.GetText(), edited.weight)) {
                             edited.weight = 1.0F;
                         }
                         if (!ParseFloat(alignTo.GetText(), alignValue) || alignValue < 1.0F) {
                             alignValue = 1.0F;
                         }
                         edited.alignTo = static_cast<std::uint32_t>(alignValue);
                         const std::string groupId = Trim(group.GetText());
                         float sharedWeight = 1.0F;
                         if (!ParseFloat(groupWeight.GetText(), sharedWeight)) {
                             sharedWeight = 1.0F;
                         }
                         self.m_document.EditSchema([&](PoseSchema& schema) {
                             const std::string newId = edited.id;
                             if (isNew) {
                                 schema.channels.push_back(std::move(edited));
                             } else if (index >= 0 && index < static_cast<int>(schema.channels.size())) {
                                 schema.channels[static_cast<std::size_t>(index)] = std::move(edited);
                             }
                             if (!isNew) {
                                 LeaveGroups(schema, originalId);
                             }
                             JoinGroup(schema, newId, groupId, sharedWeight);
                         });
                         self.Changed();
                     })}},
                   460.0F);
}

void DatabaseEditor::RemoveChannel(const int index) {
    if (index < 0 || index >= static_cast<int>(m_document.Schema().channels.size())) {
        return;
    }
    m_document.EditSchema([index](PoseSchema& schema) {
        const std::string id = schema.channels[static_cast<std::size_t>(index)].id;
        schema.channels.erase(schema.channels.begin() + index);
        LeaveGroups(schema, id);
    });
    Changed();
}

void DatabaseEditor::DuplicateChannel(const int index) {
    const auto& channels = m_document.Schema().channels;
    if (index < 0 || index >= static_cast<int>(channels.size())) {
        return;
    }
    FeatureChannel copy = channels[static_cast<std::size_t>(index)];
    copy.id += "_copy";
    m_document.EditSchema([&copy](PoseSchema& schema) { schema.channels.push_back(std::move(copy)); });
    Changed();
}

} // namespace AE::PoseDrive
