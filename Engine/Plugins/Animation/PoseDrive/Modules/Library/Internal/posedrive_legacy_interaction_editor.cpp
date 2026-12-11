// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "posedrive_takedown_editor.h"

#include "posedrive_compact_workbench.h"
#include "posedrive_editor_io.h"
#include "posedrive_graph_node.h"
#include "posedrive_ae_clip.h"
#include "posedrive_api.h"
#include "posedrive_library_clips.h"
#include "posedrive_interaction_document.h"
#include "posedrive_interaction_library.h"
#include "posedrive_runtime_databases.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <numbers>
#include <string_view>
#include <type_traits>
#include <utility>

namespace AE::PoseDrive {

namespace {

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

[[nodiscard]] bool ParseNumber(std::string_view text, double& out) {
    const std::string trimmed = Trim(text);
    if (trimmed.empty()) {
        return false;
    }
    char* end = nullptr;
    const double value = std::strtod(trimmed.c_str(), &end);
    if (end != trimmed.c_str() + trimmed.size() || !std::isfinite(value)) {
        return false;
    }
    out = value;
    return true;
}

[[nodiscard]] bool ParseFloat(std::string_view text, float& out) {
    double value = 0.0;
    if (!ParseNumber(text, value)) {
        return false;
    }
    out = static_cast<float>(value);
    return true;
}

[[nodiscard]] std::string FormatNumber(const double value) {
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%g", value);
    return buffer;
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

[[nodiscard]] ae::Widget Row(const std::string& name, const ae::Widget& widget, const std::string& tooltip = {}) {
    ae::Widget row = ae::HBox(8.0);
    ae::Widget label = ae::Label(name);
    label.FixedWidth(110.0).Color("dim");
    if (!tooltip.empty()) {
        label.Tooltip(tooltip);
    }
    row.Add(label, Centre());
    row.Add(widget, ae::Slot::Fill().Stretch(1.0F));
    return row;
}

/// A weak reference to `self`: a callback made with it does nothing once the editor is gone.
template <class F>
[[nodiscard]] auto Guard(const std::weak_ptr<LegacyInteractionEditor>& weak, F fn) {
    return [weak, fn = std::move(fn)](auto&&... args) {
        using Result = std::invoke_result_t<const F&, LegacyInteractionEditor&, decltype(args)&...>;
        if (const std::shared_ptr<LegacyInteractionEditor> self = weak.lock()) {
            return fn(*self, args...);
        }
        if constexpr (!std::is_void_v<Result>) {
            return Result{};
        }
    };
}

/// "partner.distance 0 .. 2.5", "partner.distance up to 2", "env.slope from 10".
[[nodiscard]] std::string DescribeCondition(const TraversalCondition& condition) {
    if (condition.hasMin && condition.hasMax) {
        return condition.name + " " + FormatNumber(condition.min) + " .. " + FormatNumber(condition.max);
    }
    if (condition.hasMin) {
        return condition.name + " from " + FormatNumber(condition.min);
    }
    if (condition.hasMax) {
        return condition.name + " up to " + FormatNumber(condition.max);
    }
    return condition.name;
}

[[nodiscard]] std::string DescribeHandoff(const Handoff& handoff) {
    switch (handoff.kind) {
    case HandoffKind::Release:
        return "release";
    case HandoffKind::Ragdoll:
        return "ragdoll (" + FormatNumber(handoff.impulse.x) + ", " + FormatNumber(handoff.impulse.y) + ", " + FormatNumber(handoff.impulse.z) + ")";
    case HandoffKind::Clip:
        return "clip " + handoff.clip;
    }
    return {};
}

[[nodiscard]] std::string DescribeSide(const AnchorSide side) {
    switch (side) {
    case AnchorSide::Between:
        return "between";
    case AnchorSide::Attacker:
        return "on the attacker";
    case AnchorSide::Victim:
        return "on the victim";
    }
    return {};
}

[[nodiscard]] const char* WhoName(const TakedownWho who) {
    return who == TakedownWho::Attacker ? "attacker" : "victim";
}

[[nodiscard]] const TakedownRow* RowAt(const TakedownSet& set, const int row) {
    return row >= 0 && row < static_cast<int>(set.rows.size()) ? &set.rows[static_cast<std::size_t>(row)] : nullptr;
}

} // namespace

LegacyInteractionEditor::LegacyInteractionEditor(std::string path) : m_path(std::move(path)), m_document(MakeEditorIo()) {}

LegacyInteractionEditor::~LegacyInteractionEditor() = default;

bool LegacyInteractionEditor::Start() {
    const DocumentResult result = m_document.Open(PathFromUtf8(m_path));
    if (!result.IsOk()) {
        m_error = result.message;
        return false;
    }
    m_libraries = ProjectLibraries();
    // The library is part of the interaction (what plays it finds its clips there); this shows it.
    m_checkAgainst = m_document.Set().library;
    if (!m_checkAgainst.empty() && std::ranges::find(m_libraries, m_checkAgainst) == m_libraries.end()) {
        m_libraries.push_back(m_checkAgainst);   // named by the file, not found in the project: shown so, not dropped
    }
    // The test starts with the characters one metre apart and facing each other.
    PlaceVictim();
    return true;
}

// ------------------------------------------------------------------------------------------------ widgets

ae::Widget LegacyInteractionEditor::Toolbar() {
    return BuildToolbar();
}

ae::Widget LegacyInteractionEditor::Body(const bool toolbar) {
    ae::Widget window = ae::VBox();
    if (toolbar) {
        ae::Widget bar = ae::Panel();
        bar.Add(BuildToolbar());
        window.Add(bar);
    }
    if constexpr (kCompactPoseWorkbench) {
        window.Add(CompactPoseWorkbench({
            {"Variants", BuildRowsPane()},
            {"Preview", BuildPreviewPane()},
            {"Test", CompactPoseForm(BuildTestPane())},
            {"Problems", BuildProblemsPane()},
        }), ae::Slot::Fill());
    } else {
        ae::Widget bottom = ae::SplitH();
        bottom.Add(ae::Panel().Add(BuildPreviewPane()), ae::Slot::Pane(0.0F, 420.0F).Stretch(2.0F));
        bottom.Add(ae::Panel().Add(ae::Scroll().Add(BuildTestPane())), ae::Slot::Pane(0.0F, 380.0F).Stretch(1.0F));
        bottom.Add(ae::Panel().Add(BuildProblemsPane()), ae::Slot::Pane(0.0F, 260.0F).Stretch(1.0F));
        ae::Widget body = ae::SplitV();
        body.Add(ae::Panel().Add(BuildRowsPane()), ae::Slot::Pane(0.0F, 150.0F).Stretch(1.0F));
        body.Add(bottom, ae::Slot::Pane(520.0F, 300.0F));
        window.Add(body, ae::Slot::Fill());
    }

    m_status = Dim("");
    ae::Widget footer = ae::HBox(8.0);
    footer.Add(m_status, ae::Slot::Aligned(AE_ALIGN_FILL, AE_ALIGN_CENTER).Stretch(1.0F).Margin(8.0F, 2.0F, 8.0F, 2.0F));
    window.Add(footer);
    m_shownRevision = 0U;
    return window;
}

ae::Widget LegacyInteractionEditor::BuildToolbar() {
    const std::weak_ptr<LegacyInteractionEditor> weak = weak_from_this();
    ae::Widget row = ae::HBox(4.0);
    row.Padding(4.0);
    m_saveButton = ae::ToolButton("save", "Save the interaction set", "Save");
    m_saveButton.OnClick(Guard(weak, [](LegacyInteractionEditor& self) { self.Save(); }));
    row.Add(m_saveButton, Centre());
    m_undoButton = ae::ToolButton("undo", "Undo the last edit");
    m_undoButton.OnClick(Guard(weak, [](LegacyInteractionEditor& self) {
        if (self.m_document.Undo()) {
            self.Changed();
        }
    }));
    row.Add(m_undoButton, Centre());
    m_redoButton = ae::ToolButton("redo", "Redo");
    m_redoButton.OnClick(Guard(weak, [](LegacyInteractionEditor& self) {
        if (self.m_document.Redo()) {
            self.Changed();
        }
    }));
    row.Add(m_redoButton, Centre());
    return row;
}

ae::Widget LegacyInteractionEditor::BuildRowsPane() {
    const std::weak_ptr<LegacyInteractionEditor> weak = weak_from_this();
    ae::Widget column = ae::VBox(4.0);
    column.Padding(8.0);
    ae::Widget header = ae::HBox(4.0);
    header.Add(Heading("Legacy Interaction Variants"), ae::Slot::Aligned(AE_ALIGN_FILL, AE_ALIGN_CENTER).Stretch(1.0F));
    ae::Widget add = ae::ToolButton("plus", "Add a row at the end", "Row");
    add.OnClick(Guard(weak, [](LegacyInteractionEditor& self) { self.AddRowDialog(static_cast<int>(self.m_document.Set().rows.size()) - 1); }));
    header.Add(add, Centre());
    column.Add(header);
    column.Add(Dim(kCompactPoseWorkbench
                       ? "Tap a cell to edit it. Swipe sideways for clips and results."
                       : "A row fits when all its start conditions hold; the search ranks the rows that fit. Click a cell to edit it."));
    m_rows.Columns({{"row", "Row", 90.0F, 60.0F, AE_ALIGN_START},
                    {"anchor", "Pair stands", 100.0F, 70.0F, AE_ALIGN_START},
                    {"tolerance", "Tolerance", 120.0F, 70.0F, AE_ALIGN_START},
                    {"when", "Fits when", 190.0F, 100.0F, AE_ALIGN_START},
                    {"attacker", "Attacker clip", 120.0F, 70.0F, AE_ALIGN_START},
                    {"victim", "Victim clip", 120.0F, 70.0F, AE_ALIGN_START},
                    {"exit", "At the end", 150.0F, 80.0F, AE_ALIGN_START},
                    {"interrupted", "When interrupted", 150.0F, 80.0F, AE_ALIGN_START},
                    {"test", "Test", 200.0F, 80.0F, AE_ALIGN_START}});
    m_rows.Cells(Guard(weak, [](LegacyInteractionEditor& self, const int row, const int col) { return self.CellText(row, col); }));
    m_rows.Sortable(false);
    m_rows.OnCellClick(Guard(weak, [](LegacyInteractionEditor& self, const ae::Event& event) { self.CellClicked(event.row, event.column, event.x, event.y); }));
    m_rows.OnContext(Guard(weak, [](LegacyInteractionEditor& self, const ae::Event& event) { self.ShowRowMenu(event.row, event.x, event.y); }));
    column.Add(m_rows, ae::Slot::Fill());
    return column;
}

ae::Widget LegacyInteractionEditor::BuildTestPane() {
    const std::weak_ptr<LegacyInteractionEditor> weak = weak_from_this();
    ae::Widget column = ae::VBox(6.0);
    column.Padding(8.0);
    column.Add(Heading("Test"));
    if constexpr (kCompactPoseWorkbench) {
        column.Add(Dim("Attacker: x right, z forward, yaw in radians."));
        column.Add(Dim("Victim: distance, bearing and facing relative to the attacker."));
    } else {
        column.Add(Dim("Where the two characters stand: the attacker by numbers (x right, z ahead, yaw in radians), the victim by distance, bearing and facing from the attacker. The Test column says which rows fit."));
    }
    const auto field = [&](const std::string& label, PlanarPose LegacyInteractionEditor::*pose, const int part) {
        const PlanarPose& current = this->*pose;
        const float value = part == 0 ? current.position.x : part == 1 ? current.position.z : current.yaw;
        ae::Widget input = ae::TextInput(FormatNumber(value), "0");
        input.OnChanged(Guard(weak, [pose, part](LegacyInteractionEditor& self, const ae::Event& event) {
            float parsed = 0.0F;
            if (!ParseFloat(event.text, parsed)) {
                return;
            }
            PlanarPose& target = self.*pose;
            (part == 0 ? target.position.x : part == 1 ? target.position.z : target.yaw) = parsed;
            self.PlaceVictim();
            self.m_testStale = true;
        }));
        column.Add(Row(label, input));
    };
    field("Attacker x", &LegacyInteractionEditor::m_attacker, 0);
    field("Attacker z", &LegacyInteractionEditor::m_attacker, 1);
    field("Attacker yaw", &LegacyInteractionEditor::m_attacker, 2);
    const auto slider = [&](const std::string& label, const double low, const double high, const double value, ae::Widget LegacyInteractionEditor::*readout,
                            const std::function<void(LegacyInteractionEditor&, float)>& set) {
        ae::Widget input = ae::Slider(low, high, value);
        input.OnChanged(Guard(weak, [set](LegacyInteractionEditor& self, const ae::Event& event) {
            set(self, static_cast<float>(event.value));
            self.PlaceVictim();
            self.m_testStale = true;
        }));
        this->*readout = Dim("");
        if constexpr (kCompactPoseWorkbench) {
            (this->*readout).FixedWidth(62.0);
        }
        ae::Widget line = ae::HBox(6.0);
        line.Add(input, ae::Slot::Aligned(AE_ALIGN_FILL, AE_ALIGN_CENTER).Stretch(1.0F));
        line.Add(this->*readout, ae::Slot::Aligned(AE_ALIGN_END, AE_ALIGN_CENTER));
        column.Add(Row(label, line));
    };
    slider("Victim distance", 0.0, 6.0, m_distance, &LegacyInteractionEditor::m_distanceLabel, [](LegacyInteractionEditor& self, const float v) { self.m_distance = v; });
    slider("Victim bearing", -std::numbers::pi, std::numbers::pi, m_bearing, &LegacyInteractionEditor::m_bearingLabel, [](LegacyInteractionEditor& self, const float v) { self.m_bearing = v; });
    slider("Victim facing", -std::numbers::pi, std::numbers::pi, m_facing, &LegacyInteractionEditor::m_facingLabel, [](LegacyInteractionEditor& self, const float v) { self.m_facing = v; });
    PlaceVictim();
    m_numberRows = ae::VBox(4.0);
    column.Add(m_numberRows);
    m_testResult = ae::Label("");
    m_testResult.Font("semibold");
    column.Add(m_testResult);
    return column;
}

ae::Widget LegacyInteractionEditor::BuildProblemsPane() {
    const std::weak_ptr<LegacyInteractionEditor> weak = weak_from_this();
    ae::Widget column = ae::VBox(4.0);
    column.Padding(8.0);
    column.Add(Heading("Problems"));
    column.Add(Dim("Checked against the animation library chosen in the Preview."));
    m_problemSummary = Dim("");
    column.Add(m_problemSummary);
    m_problems.Columns({{"problem", "What", 640.0F, 120.0F, AE_ALIGN_START}});
    m_problems.Cells(Guard(weak, [](LegacyInteractionEditor& self, const int row, const int) -> std::string {
        if (row < 0 || row >= static_cast<int>(self.m_problemList.size())) {
            return {};
        }
        return self.m_problemList[static_cast<std::size_t>(row)].text;
    }));
    m_problems.Sortable(false);
    column.Add(m_problems, ae::Slot::Fill());
    return column;
}

std::vector<ae::MenuItem> LegacyInteractionEditor::Menus() {
    const std::weak_ptr<LegacyInteractionEditor> weak = weak_from_this();
    std::vector<ae::MenuItem> menus;
    menus.push_back(ae::MenuItem::Submenu(
        "File", {ae::MenuItem::Item("Save", Guard(weak, [](LegacyInteractionEditor& self) { self.Save(); }), "Ctrl+S", "save"),
                 ae::MenuItem::Sep(),
                 ae::MenuItem::Item("Create Interaction Copy", Guard(weak, [](LegacyInteractionEditor& self) {
                     if (self.m_document.IsDirty()) {
                         self.SetStatus("Save or undo your edits before creating an Interaction copy.", true);
                         return;
                     }
                     static_cast<void>(LoadProjectDatabases());
                     std::filesystem::path createdPath;
                     const auto result = ExportLegacyInteractionCopy(MakeEditorIo(), PathFromUtf8(self.m_path),
                         [](const std::string& id) {
                             return FindProjectInteractionVariants(id) != nullptr || LoadedInteractions()->Find(id) != nullptr;
                         }, &createdPath);
                     if (result.IsOk() && !ae::RegisterWrittenProjectAsset(PathToUtf8(createdPath), kPoseInteractionKind)) {
                         self.SetStatus(result.message + " Could not register the copy in the project.", true);
                         return;
                     }
                     self.SetStatus(result.message, !result.IsOk());
                 }), "", "plus")}));
    menus.push_back(ae::MenuItem::Submenu(
        "Edit", {ae::MenuItem::Item("Undo", Guard(weak, [](LegacyInteractionEditor& self) {
                     if (self.m_document.Undo()) {
                         self.Changed();
                     }
                 }), "Ctrl+Z", "undo"),
                 ae::MenuItem::Item("Redo", Guard(weak, [](LegacyInteractionEditor& self) {
                     if (self.m_document.Redo()) {
                         self.Changed();
                     }
                 }), "Ctrl+Y", "redo"),
                 ae::MenuItem::Sep(),
                 ae::MenuItem::Item("Add a row...", Guard(weak, [](LegacyInteractionEditor& self) {
                     self.AddRowDialog(static_cast<int>(self.m_document.Set().rows.size()) - 1);
                 }), "", "plus")}));
    menus.push_back(ae::MenuItem::Submenu(
        "Help", {ae::MenuItem::Item("An interaction row pairs the initiator and recipient clips.", {}).Disabled(),
                 ae::MenuItem::Item("It fits when its start conditions hold; the clips' names are those in the animation library.", {}).Disabled()}));
    return menus;
}

// ------------------------------------------------------------------------------------------------ frame

void LegacyInteractionEditor::Frame() {
    // Undo and redo bring the library back with the rest of the document.
    if (m_checkAgainst != m_document.Set().library) {
        m_checkAgainst = m_document.Set().library;
        if (m_libraryCombo) {
            const auto shown = std::ranges::find(m_libraries, m_checkAgainst);
            m_libraryCombo.Selected(shown == m_libraries.end() ? 0 : static_cast<int>(shown - m_libraries.begin()) + 1);
        }
    }
    Refresh();
    TickPreview();
    if (m_document.IsDirty() != m_shownDirty) {
        m_shownDirty = m_document.IsDirty();
        if (m_onDirty) {
            m_onDirty(m_shownDirty);
        }
    }
}

void LegacyInteractionEditor::SetStatus(const std::string& text, const bool problem) {
    if (m_status) {
        m_status.Text(text).Color(problem ? "error" : "dim");
    }
}

void LegacyInteractionEditor::Report(const std::string& refusal) {
    if (refusal.empty()) {
        Changed();
        SetStatus({});
    } else {
        SetStatus(refusal, true);
    }
}

std::vector<std::string> LegacyInteractionEditor::GraphNumbersRead() const {
    std::vector<std::string> names;
    for (const TakedownRow& row : m_document.Set().rows) {
        for (const TraversalCondition& condition : row.pair.start) {
            if (!IsPartnerName(condition.name) && std::ranges::find(names, condition.name) == names.end()) {
                names.push_back(condition.name);
            }
        }
    }
    return names;
}

void LegacyInteractionEditor::Refresh() {
    m_saveButton.Enabled(m_document.IsDirty());
    m_undoButton.Enabled(m_document.CanUndo());
    m_redoButton.Enabled(m_document.CanRedo());
    if (m_shownRevision == m_revision && !m_testStale) {
        return;
    }
    if (m_shownRevision != m_revision) {
        m_shownRevision = m_revision;
        std::string structure;
        for (const std::string& name : GraphNumbersRead()) {
            structure += name + ";";
        }
        if (structure != m_structure || m_structure.empty()) {
            m_structure = structure.empty() ? ";" : structure;
            RebuildNumbersStrip();
        }
        std::vector<std::string> clips = LibraryClips();
        const bool checked = !m_checkAgainst.empty() && !clips.empty();
        m_problemList = checked ? m_document.Problems([&clips](const std::string& clip) { return std::ranges::find(clips, clip) != clips.end(); })
                                : m_document.Problems();
        m_problems.Rows(static_cast<int>(m_problemList.size())).Refresh();
        std::string summary = m_problemList.empty() ? "No problems." : std::to_string(m_problemList.size()) + " to look at.";
        if (!m_checkAgainst.empty() && clips.empty()) {
            summary += " The library " + m_checkAgainst + " has no clips or cannot be read, so the clips were not checked.";
        }
        m_problemSummary.Text(summary);
    }
    m_testStale = false;
    RunTest();
    m_rows.Rows(static_cast<int>(m_document.Set().rows.size())).Refresh();
}

void LegacyInteractionEditor::RebuildNumbersStrip() {
    const std::weak_ptr<LegacyInteractionEditor> weak = weak_from_this();
    m_numberRows.Clear();
    const std::vector<std::string> names = GraphNumbersRead();
    std::erase_if(m_graphNumbers, [&](const auto& entry) { return std::ranges::find(names, entry.first) == names.end(); });
    for (const std::string& name : names) {
        const auto found = m_graphNumbers.find(name);
        ae::Widget field = ae::TextInput(found == m_graphNumbers.end() ? std::string{} : FormatNumber(found->second), "not set");
        field.OnChanged(Guard(weak, [name](LegacyInteractionEditor& self, const ae::Event& event) {
            double value = 0.0;
            if (ParseNumber(event.text, value)) {
                self.m_graphNumbers[name] = value;
            } else {
                self.m_graphNumbers.erase(name);
            }
            self.m_testStale = true;
        }));
        m_numberRows.Add(Row(name, field, "A number of the graph a start condition reads"));
    }
}

void LegacyInteractionEditor::RunTest() {
    const std::map<std::string, double> numbers = m_graphNumbers;
    m_test = m_document.Test(m_attacker, m_victim, [numbers](const std::string& name, double& out) {
        const auto found = numbers.find(name);
        if (found == numbers.end()) {
            return false;
        }
        out = found->second;
        return true;
    });
    std::string text;
    if (!m_test.problem.empty()) {
        text = m_test.problem;
    } else if (m_test.ranked.empty()) {
        text = "No row fits where they stand.";
    } else {
        const auto& rows = m_document.Set().rows;
        text = "Fits: ";
        for (std::size_t i = 0U; i < m_test.ranked.size(); ++i) {
            text += (i == 0U ? "" : ", ") + rows[m_test.ranked[i]].id;
        }
        text += ". Most comfortable: " + rows[m_test.ranked.front()].id + ".";
    }
    m_testResult.Text(text).Color(m_test.ranked.empty() ? "error" : "text");
}

// ------------------------------------------------------------------------------------------------ the table

std::string LegacyInteractionEditor::CellText(const int row, const int column) const {
    const TakedownRow* value = RowAt(m_document.Set(), row);
    if (value == nullptr) {
        return {};
    }
    switch (column) {
    case 0:
        return value->id;
    case 1:
        return DescribeSide(value->anchor);
    case 2:
        return FormatNumber(value->toleranceGround) + " m, " + FormatNumber(value->toleranceTurn) + " rad";
    case 3: {
        std::string text;
        for (const TraversalCondition& condition : value->pair.start) {
            text += (text.empty() ? "" : "  and  ") + DescribeCondition(condition);
        }
        return text.empty() ? "anywhere" : text;
    }
    case 4:
        return value->pair.roles.size() > 0U ? value->pair.roles[0].clip : std::string{};
    case 5:
        return value->pair.roles.size() > 1U ? value->pair.roles[1].clip : std::string{};
    case 6:
        return "A: " + DescribeHandoff(value->exit.attacker) + "  V: " + DescribeHandoff(value->exit.victim);
    case 7:
        return "A: " + DescribeHandoff(value->interrupted.attacker) + "  V: " + DescribeHandoff(value->interrupted.victim);
    default:
        break;
    }
    if (static_cast<std::size_t>(row) >= m_test.rows.size()) {
        return {};
    }
    const TakedownTestRow& test = m_test.rows[static_cast<std::size_t>(row)];
    if (!test.fits) {
        return test.reason;
    }
    const bool best = !m_test.ranked.empty() && m_test.ranked.front() == static_cast<std::size_t>(row);
    return std::string(best ? "BEST" : "fits") + (test.ready ? ", in place" : ", needs to move (" + FormatNumber(test.attackerGround) + " / " + FormatNumber(test.victimGround) + " m)");
}

void LegacyInteractionEditor::CellClicked(const int row, const int column, const float x, const float y) {
    switch (column) {
    case 0:
        ShowRowMenu(row, x, y);
        break;
    case 1:
        ShowAnchorMenu(row, x, y);
        break;
    case 2:
        ToleranceDialog(row);
        break;
    case 3:
        ShowConditionsMenu(row, x, y);
        break;
    case 4:
        ShowClipMenu(row, TakedownWho::Attacker, x, y);
        break;
    case 5:
        ShowClipMenu(row, TakedownWho::Victim, x, y);
        break;
    case 6:
        ShowHandoffMenu(row, HandoffSlot::Exit, x, y);
        break;
    case 7:
        ShowHandoffMenu(row, HandoffSlot::Interrupted, x, y);
        break;
    default:
        break;
    }
}

void LegacyInteractionEditor::ShowRowMenu(const int row, const float x, const float y) {
    const auto& rows = m_document.Set().rows;
    if (RowAt(m_document.Set(), row) == nullptr) {
        return;
    }
    const std::weak_ptr<LegacyInteractionEditor> weak = weak_from_this();
    const std::size_t index = static_cast<std::size_t>(row);
    std::vector<ae::MenuItem> items;
    items.push_back(ae::MenuItem::Item("Rename...", Guard(weak, [index](LegacyInteractionEditor& self) {
                        const auto& all = self.m_document.Set().rows;
                        if (index >= all.size()) {
                            return;
                        }
                        self.AskText("Rename row", "Name", all[index].id, "Rename", [weak = self.weak_from_this(), index](const std::string& name) {
                            if (const auto editor = weak.lock()) {
                                editor->Report(editor->m_document.RenameRow(index, name));
                            }
                        });
                    }), "", "settings"));
    items.push_back(ae::MenuItem::Item("Add a row below...", Guard(weak, [row](LegacyInteractionEditor& self) { self.AddRowDialog(row); }), "", "plus"));
    items.push_back(ae::MenuItem::Item("Duplicate", Guard(weak, [index](LegacyInteractionEditor& self) { self.Report(self.m_document.DuplicateRow(index)); }), "", "duplicate"));
    items.push_back(ae::MenuItem::Item("Clip anchors...", Guard(weak, [row](LegacyInteractionEditor& self) { self.AnchorsDialog(row); })));
    items.push_back(ae::MenuItem::Sep());
    ae::MenuItem up = ae::MenuItem::Item("Move up", Guard(weak, [index](LegacyInteractionEditor& self) { self.Report(self.m_document.MoveRow(index, index - 1U)); }));
    up.enabled = index > 0U;
    ae::MenuItem down = ae::MenuItem::Item("Move down", Guard(weak, [index](LegacyInteractionEditor& self) { self.Report(self.m_document.MoveRow(index, index + 1U)); }));
    down.enabled = index + 1U < rows.size();
    items.push_back(std::move(up));
    items.push_back(std::move(down));
    items.push_back(ae::MenuItem::Sep());
    ae::MenuItem remove = ae::MenuItem::Item("Remove", Guard(weak, [index](LegacyInteractionEditor& self) { self.Report(self.m_document.RemoveRow(index)); }), "", "trash");
    remove.enabled = rows.size() > 1U;
    items.push_back(std::move(remove));
    ae::ShowMenu(items, x, y);
}

void LegacyInteractionEditor::ShowAnchorMenu(const int row, const float x, const float y) {
    if (RowAt(m_document.Set(), row) == nullptr) {
        return;
    }
    const std::weak_ptr<LegacyInteractionEditor> weak = weak_from_this();
    const std::size_t index = static_cast<std::size_t>(row);
    std::vector<ae::MenuItem> items;
    for (const AnchorSide side : {AnchorSide::Between, AnchorSide::Attacker, AnchorSide::Victim}) {
        items.push_back(ae::MenuItem::Item(DescribeSide(side), Guard(weak, [index, side](LegacyInteractionEditor& self) {
                                               self.Report(self.m_document.SetAnchorSide(index, side));
                                           })));
    }
    ae::ShowMenu(items, x, y);
}

void LegacyInteractionEditor::ShowConditionsMenu(const int row, const float x, const float y) {
    const TakedownRow* value = RowAt(m_document.Set(), row);
    if (value == nullptr) {
        return;
    }
    const std::weak_ptr<LegacyInteractionEditor> weak = weak_from_this();
    const std::size_t index = static_cast<std::size_t>(row);
    std::vector<ae::MenuItem> items;
    items.push_back(ae::MenuItem::Item("Add a condition...", Guard(weak, [row](LegacyInteractionEditor& self) { self.ConditionDialog(row, -1); }), "", "plus"));
    std::vector<ae::MenuItem> edit;
    std::vector<ae::MenuItem> remove;
    for (std::size_t i = 0U; i < value->pair.start.size(); ++i) {
        const std::string text = DescribeCondition(value->pair.start[i]);
        const int condition = static_cast<int>(i);
        edit.push_back(ae::MenuItem::Item(text, Guard(weak, [row, condition](LegacyInteractionEditor& self) { self.ConditionDialog(row, condition); })));
        remove.push_back(ae::MenuItem::Item(text, Guard(weak, [index, i](LegacyInteractionEditor& self) {
                             self.Report(self.m_document.RemoveStartCondition(index, i));
                         })));
    }
    items.push_back(ae::MenuItem::Submenu("Edit a condition", std::move(edit)));
    items.push_back(ae::MenuItem::Submenu("Remove a condition", std::move(remove)));
    ae::ShowMenu(items, x, y);
}

void LegacyInteractionEditor::ShowClipMenu(const int row, const TakedownWho who, const float x, const float y) {
    if (RowAt(m_document.Set(), row) == nullptr) {
        return;
    }
    const std::weak_ptr<LegacyInteractionEditor> weak = weak_from_this();
    const std::size_t index = static_cast<std::size_t>(row);
    std::vector<ae::MenuItem> items;
    items.push_back(ae::MenuItem::Item("Type a name...", Guard(weak, [index, who](LegacyInteractionEditor& self) {
                        const auto& all = self.m_document.Set().rows;
                        if (index >= all.size() || all[index].pair.roles.size() < 2U) {
                            return;
                        }
                        const std::string current = all[index].pair.roles[who == TakedownWho::Attacker ? 0U : 1U].clip;
                        self.AskText(std::string("Clip of the ") + WhoName(who), "Clip name", current, "Apply",
                                     [weak = self.weak_from_this(), index, who](const std::string& name) {
                                         if (const auto editor = weak.lock()) {
                                             editor->Report(editor->m_document.SetClip(index, who, name));
                                         }
                                     });
                    }), "", "settings"));
    const std::vector<std::string> clips = LibraryClips();
    if (clips.empty()) {
        items.push_back(ae::MenuItem::Item("Choose an animation library in the Preview to pick from its clips.", {}).Disabled());
        ae::ShowMenu(items, x, y);
        return;
    }
    items.push_back(ae::MenuItem::Sep());
    for (const std::string& clip : clips) {
        items.push_back(ae::MenuItem::Item(clip, Guard(weak, [index, who, clip](LegacyInteractionEditor& self) {
                                               self.Report(self.m_document.SetClip(index, who, clip));
                                           }),
                                           "", "anim_clip"));
    }
    ae::ShowMenu(items, x, y);
}

void LegacyInteractionEditor::ShowHandoffMenu(const int row, const HandoffSlot slot, const float x, const float y) {
    if (RowAt(m_document.Set(), row) == nullptr) {
        return;
    }
    const std::weak_ptr<LegacyInteractionEditor> weak = weak_from_this();
    std::vector<ae::MenuItem> items;
    for (const TakedownWho who : {TakedownWho::Attacker, TakedownWho::Victim}) {
        const std::string name = who == TakedownWho::Attacker ? "The attacker..." : "The victim...";
        items.push_back(ae::MenuItem::Item(name, Guard(weak, [row, slot, who](LegacyInteractionEditor& self) { self.HandoffDialog(row, slot, who); }), "", "settings"));
    }
    ae::ShowMenu(items, x, y);
}

// ------------------------------------------------------------------------------------------------ dialogs

void LegacyInteractionEditor::AskText(const std::string& title, const std::string& label, const std::string& initial, const std::string& accept,
                             std::function<void(const std::string&)> onAccepted) {
    const ae::Widget field = ae::TextInput(initial, label);
    ae::Widget form = ae::VBox(6.0);
    form.Padding(8.0);
    form.Add(Row(label, field));
    ae::ShowDialog(title, form,
                   {{"Cancel", false, {}},
                    {accept, true, [field, onAccepted = std::move(onAccepted)] { onAccepted(Trim(field.GetText())); }}},
                   380.0F);
}

void LegacyInteractionEditor::AddRowDialog(const int after) {
    const std::weak_ptr<LegacyInteractionEditor> weak = weak_from_this();
    AskText("Add Row", "Name", {}, "Add", [weak, after](const std::string& id) {
        if (const auto editor = weak.lock()) {
            editor->Report(editor->m_document.AddRow(after, id));
        }
    });
}

void LegacyInteractionEditor::ToleranceDialog(const int row) {
    const TakedownRow* value = RowAt(m_document.Set(), row);
    if (value == nullptr) {
        return;
    }
    const ae::Widget ground = ae::TextInput(FormatNumber(value->toleranceGround), "metres");
    const ae::Widget turn = ae::TextInput(FormatNumber(value->toleranceTurn), "radians");
    ae::Widget form = ae::VBox(6.0);
    form.Padding(8.0);
    form.Add(Dim("How far each character may stand from where its clip wants it for the row to start at once."));
    form.Add(Row("Ground", ground, "Metres on the ground"));
    form.Add(Row("Turn", turn, "Radians of facing"));
    const std::weak_ptr<LegacyInteractionEditor> weak = weak_from_this();
    ae::ShowDialog("Tolerance", form,
                   {{"Cancel", false, {}},
                    {"Apply", true, Guard(weak, [row, ground, turn](LegacyInteractionEditor& self) {
                         float g = 0.0F;
                         float t = 0.0F;
                         if (!ParseFloat(ground.GetText(), g) || !ParseFloat(turn.GetText(), t)) {
                             self.SetStatus("The tolerance needs two numbers.", true);
                             return;
                         }
                         self.Report(self.m_document.SetTolerance(static_cast<std::size_t>(row), g, t));
                     })}},
                   400.0F);
}

void LegacyInteractionEditor::ConditionDialog(const int row, const int condition) {
    const TakedownRow* value = RowAt(m_document.Set(), row);
    if (value == nullptr || condition >= static_cast<int>(value->pair.start.size())) {
        return;
    }
    TraversalCondition current;
    current.name = "partner.distance";
    current.hasMin = current.hasMax = true;
    current.min = 0.0;
    current.max = 2.5;
    if (condition >= 0) {
        current = value->pair.start[static_cast<std::size_t>(condition)];
    }
    const ae::Widget number = ae::TextInput(current.name, "A number the row reads");
    const ae::Widget low = ae::TextInput(current.hasMin ? FormatNumber(current.min) : "", "empty: open");
    const ae::Widget high = ae::TextInput(current.hasMax ? FormatNumber(current.max) : "", "empty: open");
    ae::Widget form = ae::VBox(6.0);
    form.Padding(8.0);
    form.Add(Dim("Partner numbers: partner.distance, partner.height, partner.bearing, partner.facing, partner.angle, partner.turn."));
    form.Add(Dim("Any other name is a number of the graph (give it a value in the test strip)."));
    form.Add(Row("Number", number, "A partner number or a graph parameter"));
    form.Add(Row("From", low, "The lowest value that fits, included; empty for no lower limit"));
    form.Add(Row("To", high, "The highest value that fits, included; empty for no upper limit"));
    const std::weak_ptr<LegacyInteractionEditor> weak = weak_from_this();
    ae::ShowDialog(condition >= 0 ? "Edit Condition" : "Add Condition", form,
                   {{"Cancel", false, {}},
                    {"Apply", true, Guard(weak, [row, condition, number, low, high](LegacyInteractionEditor& self) {
                         TraversalCondition parsed;
                         parsed.name = Trim(number.GetText());
                         if (!Trim(low.GetText()).empty() && !(parsed.hasMin = ParseNumber(low.GetText(), parsed.min))) {
                             self.SetStatus("\"From\" is not a number.", true);
                             return;
                         }
                         if (!Trim(high.GetText()).empty() && !(parsed.hasMax = ParseNumber(high.GetText(), parsed.max))) {
                             self.SetStatus("\"To\" is not a number.", true);
                             return;
                         }
                         const std::size_t index = static_cast<std::size_t>(row);
                         self.Report(condition >= 0 ? self.m_document.SetStartCondition(index, static_cast<std::size_t>(condition), parsed)
                                                    : self.m_document.AddStartCondition(index, parsed));
                     })}},
                   520.0F);
}

void LegacyInteractionEditor::HandoffDialog(const int row, const HandoffSlot slot, const TakedownWho who) {
    const TakedownRow* value = RowAt(m_document.Set(), row);
    if (value == nullptr) {
        return;
    }
    const HandoffPair& pair = slot == HandoffSlot::Exit ? value->exit : value->interrupted;
    const Handoff& current = who == TakedownWho::Attacker ? pair.attacker : pair.victim;
    const ae::Widget kind = ae::Combo({"Release (back to the graph)", "Ragdoll", "Clip"}, static_cast<int>(current.kind));
    const ae::Widget clip = ae::TextInput(current.clip, "only for Clip");
    const ae::Widget blend = ae::TextInput(FormatNumber(current.blend), "seconds, 0 to 10");
    const ae::Widget ix = ae::TextInput(FormatNumber(current.impulse.x), "right, m/s");
    const ae::Widget iy = ae::TextInput(FormatNumber(current.impulse.y), "up, m/s");
    const ae::Widget iz = ae::TextInput(FormatNumber(current.impulse.z), "ahead, m/s");
    ae::Widget form = ae::VBox(6.0);
    form.Padding(8.0);
    form.Add(Dim(std::string("What happens to the ") + WhoName(who) + (slot == HandoffSlot::Exit ? " when the clip ends." : " when the interaction is interrupted.")));
    form.Add(Row("Then", kind));
    form.Add(Row("Clip", clip, "The clip played after, for Clip"));
    form.Add(Row("Blend", blend, "Seconds to blend, 0 to 10"));
    form.Add(Row("Push right", ix, "Ragdoll start velocity in the character's own frame, m/s"));
    form.Add(Row("Push up", iy));
    form.Add(Row("Push ahead", iz));
    const std::weak_ptr<LegacyInteractionEditor> weak = weak_from_this();
    ae::ShowDialog("Handoff of the " + std::string(WhoName(who)), form,
                   {{"Cancel", false, {}},
                    {"Apply", true, Guard(weak, [row, slot, who, kind, clip, blend, ix, iy, iz](LegacyInteractionEditor& self) {
                         Handoff parsed;
                         const int selected = kind.SelectedIndex();
                         parsed.kind = selected == 1 ? HandoffKind::Ragdoll : selected == 2 ? HandoffKind::Clip : HandoffKind::Release;
                         if (parsed.kind == HandoffKind::Clip) {
                             parsed.clip = Trim(clip.GetText());
                         }
                         if (!ParseFloat(blend.GetText(), parsed.blend)) {
                             self.SetStatus("\"Blend\" is not a number.", true);
                             return;
                         }
                         if (parsed.kind == HandoffKind::Ragdoll &&
                             (!ParseFloat(ix.GetText(), parsed.impulse.x) || !ParseFloat(iy.GetText(), parsed.impulse.y) || !ParseFloat(iz.GetText(), parsed.impulse.z))) {
                             self.SetStatus("The push needs three numbers.", true);
                             return;
                         }
                         self.Report(self.m_document.SetHandoff(static_cast<std::size_t>(row), slot, who, parsed));
                     })}},
                   460.0F);
}

void LegacyInteractionEditor::AnchorsDialog(const int row) {
    const TakedownRow* value = RowAt(m_document.Set(), row);
    if (value == nullptr || value->pair.roles.size() < 2U) {
        return;
    }
    std::vector<ae::Widget> fields;
    ae::Widget form = ae::VBox(6.0);
    form.Padding(8.0);
    form.Add(Dim("Where each clip is built around, in the clip's own root frame (x right, y up, z ahead, yaw in radians)."));
    for (std::size_t who = 0U; who < 2U; ++who) {
        const PlanarPose& anchor = value->pair.roles[who].anchor;
        const std::string name = who == 0U ? "Attacker" : "Victim";
        const float parts[4] = {anchor.position.x, anchor.position.y, anchor.position.z, anchor.yaw};
        const char* labels[4] = {" x", " y", " z", " yaw"};
        for (int i = 0; i < 4; ++i) {
            fields.push_back(ae::TextInput(FormatNumber(parts[i]), "0"));
            form.Add(Row(name + labels[i], fields.back()));
        }
    }
    const std::weak_ptr<LegacyInteractionEditor> weak = weak_from_this();
    ae::ShowDialog("Clip Anchors", form,
                   {{"Cancel", false, {}},
                    {"Apply", true, Guard(weak, [row, fields](LegacyInteractionEditor& self) {
                         PlanarPose anchors[2];
                         for (std::size_t who = 0U; who < 2U; ++who) {
                             float parts[4] = {};
                             for (std::size_t i = 0U; i < 4U; ++i) {
                                 if (!ParseFloat(fields[who * 4U + i].GetText(), parts[i])) {
                                     self.SetStatus("Every anchor value needs a number.", true);
                                     return;
                                 }
                             }
                             anchors[who].position = Math::Vector3{parts[0], parts[1], parts[2]};
                             anchors[who].yaw = parts[3];
                         }
                         const std::size_t index = static_cast<std::size_t>(row);
                         std::string refusal = self.m_document.SetRoleAnchor(index, TakedownWho::Attacker, anchors[0]);
                         if (refusal.empty()) {
                             refusal = self.m_document.SetRoleAnchor(index, TakedownWho::Victim, anchors[1]);
                         }
                         self.Report(refusal);
                     })}},
                   460.0F);
}

// ------------------------------------------------------------------------------------------------ preview

ae::Widget LegacyInteractionEditor::BuildPreviewPane() {
    const std::weak_ptr<LegacyInteractionEditor> weak = weak_from_this();
    ae::Widget column = ae::VBox(4.0);
    column.Padding(8.0);
    column.Add(Heading("Preview"));
    std::vector<std::string> items{"(none)"};
    for (const std::string& library : m_libraries) {
        items.push_back(library);
    }
    const auto chosen = std::ranges::find(m_libraries, m_checkAgainst);
    m_libraryCombo = ae::Combo(items, chosen == m_libraries.end() ? 0 : static_cast<int>(chosen - m_libraries.begin()) + 1);
    m_libraryCombo.OnChanged(Guard(weak, [](LegacyInteractionEditor& self, const ae::Event& event) {
        const int index = event.row - 1;
        const std::string chosen = index >= 0 && index < static_cast<int>(self.m_libraries.size()) ? self.m_libraries[static_cast<std::size_t>(index)] : std::string{};
        // Kept in the takedown (saved with it), so a node or a command needs only the takedown.
        self.Report(self.m_document.SetLibrary(chosen));
    }));
    column.Add(Row("Animation library", m_libraryCombo, "The library the clips come from, saved with the interaction; it also checks the clip names under Problems"));
    ae::Widget clipRow = kCompactPoseWorkbench ? ae::HBox(8.0) : ae::Widget{};
    for (std::size_t who = 0U; who < 2U; ++who) {
        m_clipCombos[who] = ae::Combo({"(choose a clip)"}, 0);
        const TakedownWho role = who == 0U ? TakedownWho::Attacker : TakedownWho::Victim;
        m_clipCombos[who].OnChanged(Guard(weak, [role](LegacyInteractionEditor& self, const ae::Event& event) {
            const std::vector<std::string> clips = self.LibraryClips();
            const int index = event.row - 1;
            if (index < 0 || index >= static_cast<int>(clips.size())) {
                return;
            }
            self.Report(self.m_document.SetClip(static_cast<std::size_t>(self.SelectedRow()), role, clips[static_cast<std::size_t>(index)]));
        }));
        ae::Widget picker = Row(who == 0U ? "Attacker clip" : "Victim clip", m_clipCombos[who],
                                "The clip this character plays in the selected row");
        if constexpr (kCompactPoseWorkbench) {
            clipRow.Add(picker, ae::Slot::Fill().Stretch(1.0F));
        } else {
            column.Add(picker);
        }
    }
    if constexpr (kCompactPoseWorkbench) {
        column.Add(clipRow);
    }
    m_previewNote = Dim("");
    column.Add(m_previewNote);
    if (m_view) {
        column.Add(m_view.GetWidget(), ae::Slot::Fill());
    } else {
        column.Add(Dim("The editor cannot show a 3D preview."), ae::Slot::Fill());
    }
    ae::Widget transport = ae::HBox(6.0);
    m_playButton = ae::ToolButton("pause", "Play or pause both clips");
    m_playButton.OnClick(Guard(weak, [](LegacyInteractionEditor& self) { self.m_playing = !self.m_playing; }));
    transport.Add(m_playButton, Centre());
    m_scrubber = ae::Slider(0.0, 1.0, 0.0);
    m_scrubber.OnChanged(Guard(weak, [](LegacyInteractionEditor& self, const ae::Event& event) {
        self.m_seeking = true;
        double duration = 0.0;
        for (const auto& clip : self.m_previewClips) {
            duration = clip ? std::max(duration, clip->Duration()) : duration;
        }
        self.m_time = static_cast<double>(event.value) * duration;
    }));
    m_scrubber.OnCommit(Guard(weak, [](LegacyInteractionEditor& self, const ae::Event&) { self.m_seeking = false; }));
    transport.Add(m_scrubber, ae::Slot::Aligned(AE_ALIGN_FILL, AE_ALIGN_CENTER).Stretch(1.0F));
    m_clock = Dim("0.00 / 0.00 s", "regular");
    transport.Add(m_clock, Centre());
    column.Add(transport);
    return column;
}

int LegacyInteractionEditor::SelectedRow() const {
    const int count = static_cast<int>(m_document.Set().rows.size());
    for (const int row : m_rows.Selection()) {
        if (row >= 0 && row < count) {
            return row;
        }
    }
    return 0;
}

void LegacyInteractionEditor::PlaceVictim() {
    const float sine = std::sin(m_bearing + m_attacker.yaw);
    const float cosine = std::cos(m_bearing + m_attacker.yaw);
    m_victim.position = Math::Vector3{m_attacker.position.x + m_distance * sine, m_attacker.position.y, m_attacker.position.z + m_distance * cosine};
    m_victim.yaw = m_facing;
    char text[32];
    if (m_distanceLabel) {
        std::snprintf(text, sizeof(text), "%.2f m", m_distance);
        m_distanceLabel.Text(text);
    }
    if (m_bearingLabel) {
        std::snprintf(text, sizeof(text), "%.2f rad", m_bearing);
        m_bearingLabel.Text(text);
    }
    if (m_facingLabel) {
        std::snprintf(text, sizeof(text), "%.2f rad", m_facing);
        m_facingLabel.Text(text);
    }
}

void LegacyInteractionEditor::SyncClipCombos(const TakedownRow& row) {
    const std::vector<std::string> clips = LibraryClips();
    std::vector<std::string> items{clips.empty() ? "(no library chosen)" : "(choose a clip)"};
    items.insert(items.end(), clips.begin(), clips.end());
    for (std::size_t who = 0U; who < 2U && row.pair.roles.size() > who; ++who) {
        const auto found = std::ranges::find(clips, row.pair.roles[who].clip);
        m_clipCombos[who].Items(items).Selected(found == clips.end() ? 0 : static_cast<int>(found - clips.begin()) + 1);
        m_clipCombos[who].Enabled(!clips.empty());
    }
}

void LegacyInteractionEditor::LoadPreviewClips() {
    for (auto& clip : m_previewClips) {
        clip.reset();
    }
    const TakedownRow* row = RowAt(m_document.Set(), SelectedRow());
    if (row == nullptr || row->pair.roles.size() < 2U || m_checkAgainst.empty()) {
        return;
    }
    const std::vector<ClipName> names = ReadLibraryClipNames(m_checkAgainst);
    for (std::size_t who = 0U; who < 2U; ++who) {
        const auto found = std::ranges::find_if(names, [&](const ClipName& n) { return n.name == row->pair.roles[who].clip; });
        if (found == names.end()) {
            continue;
        }
        const std::string path = ae::ResolveGuid(found->clip);
        std::shared_ptr<const PoseClip> clip = path.empty() ? nullptr : LoadPoseClip(path);
        if (clip != nullptr && clip->Skeletal()) {
            m_previewClips[who] = std::move(clip);
        }
    }
}

namespace {

void AddLine(std::vector<AeViewBone>& bones, const Math::Vector3& a, const Math::Vector3& b, const float r, const float g, const float blue) {
    AeViewBone bone{};
    bone.head[0] = a.x;
    bone.head[1] = a.y;
    bone.head[2] = a.z;
    bone.tail[0] = b.x;
    bone.tail[1] = b.y;
    bone.tail[2] = b.z;
    bone.hasColor = 1;
    bone.color[0] = r;
    bone.color[1] = g;
    bone.color[2] = blue;
    bones.push_back(bone);
}

/// A ring of `radius` metres on the ground around `centre`, and a cross at its centre.
void AddRing(std::vector<AeViewBone>& bones, const Math::Vector3& centre, const float radius, const float r, const float g, const float b) {
    constexpr int kSegments = 32;
    const float lift = 0.02F;
    for (int i = 0; i < kSegments; ++i) {
        const float a0 = 2.0F * std::numbers::pi_v<float> * static_cast<float>(i) / kSegments;
        const float a1 = 2.0F * std::numbers::pi_v<float> * static_cast<float>(i + 1) / kSegments;
        AddLine(bones, Math::Vector3{centre.x + radius * std::sin(a0), lift, centre.z + radius * std::cos(a0)},
                Math::Vector3{centre.x + radius * std::sin(a1), lift, centre.z + radius * std::cos(a1)}, r, g, b);
    }
}

void AddCross(std::vector<AeViewBone>& bones, const Math::Vector3& at, const float arm, const float r, const float g, const float b) {
    AddLine(bones, Math::Vector3{at.x - arm, 0.02F, at.z}, Math::Vector3{at.x + arm, 0.02F, at.z}, r, g, b);
    AddLine(bones, Math::Vector3{at.x, 0.02F, at.z - arm}, Math::Vector3{at.x, 0.02F, at.z + arm}, r, g, b);
}

/// An arrow on the ground from `pose` along its facing.
void AddFacing(std::vector<AeViewBone>& bones, const PlanarPose& pose, const float r, const float g, const float b) {
    const float sine = std::sin(pose.yaw);
    const float cosine = std::cos(pose.yaw);
    AddLine(bones, Math::Vector3{pose.position.x, 0.02F, pose.position.z},
            Math::Vector3{pose.position.x + 0.5F * sine, 0.02F, pose.position.z + 0.5F * cosine}, r, g, b);
}

} // namespace

std::vector<AeViewBone> LegacyInteractionEditor::PreviewBones(const TakedownRow& row) {
    std::vector<AeViewBone> bones;
    const TakedownAlignment alignment = AlignTakedown(row, m_attacker, m_victim);
    // Where the two stand now: a cross and an arrow for the facing, in the character's colour (dark).
    AddCross(bones, m_attacker.position, 0.12F, 0.55F, 0.28F, 0.20F);
    AddFacing(bones, m_attacker, 0.55F, 0.28F, 0.20F);
    AddCross(bones, m_victim.position, 0.12F, 0.20F, 0.35F, 0.55F);
    AddFacing(bones, m_victim, 0.20F, 0.35F, 0.55F);
    if (!alignment.valid) {
        return bones;
    }
    AddCross(bones, alignment.anchor.position, 0.2F, 0.9F, 0.9F, 0.9F);
    const PlanarPose places[2] = {alignment.attackerPlace, alignment.victimPlace};
    const bool ready[2] = {alignment.attackerReady, alignment.victimReady};
    const float colours[2][3] = {{0.95F, 0.45F, 0.30F}, {0.35F, 0.65F, 0.95F}};
    for (std::size_t who = 0U; who < 2U; ++who) {
        // The ring is where the character has to stand, as wide as the row lets it be off; green once it is within.
        AddRing(bones, places[who].position, row.toleranceGround, ready[who] ? 0.3F : 0.95F, ready[who] ? 0.85F : 0.75F, ready[who] ? 0.4F : 0.2F);
        AddFacing(bones, places[who], colours[who][0], colours[who][1], colours[who][2]);
        if (!m_previewClips[who]) {
            continue;
        }
        const std::vector<Api::PosedJoint> pose = Api::SamplePose(*m_previewClips[who], m_time, false);
        if (pose.empty()) {
            continue;
        }
        // The clip plays from where its root starts: the root's ground position at the start is the origin, and the
        // character stands on the place (turned to its facing).
        float originX = 0.0F;
        float originZ = 0.0F;
        const std::vector<Api::PosedJoint> first = Api::SamplePose(*m_previewClips[who], 0.0, false);
        for (const Api::PosedJoint& joint : first) {
            if (joint.parent < 0) {
                originX = joint.x;
                originZ = joint.z;
                break;
            }
        }
        const auto world = [&](const Api::PosedJoint& joint) {
            return TransformPoint(places[who], Math::Vector3{joint.x - originX, joint.y, joint.z - originZ});
        };
        for (const Api::PosedJoint& joint : pose) {
            if (joint.parent < 0 || static_cast<std::size_t>(joint.parent) >= pose.size()) {
                continue;
            }
            AddLine(bones, world(pose[static_cast<std::size_t>(joint.parent)]), world(joint), colours[who][0], colours[who][1], colours[who][2]);
        }
    }
    return bones;
}

void LegacyInteractionEditor::TickPreview() {
    if (!m_view) {
        return;
    }
    const int selected = SelectedRow();
    const TakedownRow* row = RowAt(m_document.Set(), selected);
    if (row == nullptr || row->pair.roles.size() < 2U) {
        return;
    }
    // What the clips depend on: the row, its clip names and the library. A change loads them again.
    const std::string key = std::to_string(selected) + "|" + row->pair.roles[0].clip + "|" + row->pair.roles[1].clip + "|" + m_checkAgainst;
    if (key != m_previewKey) {
        m_previewKey = key;
        m_time = 0.0;
        LoadPreviewClips();
        m_previewTicks = 0;
        std::string note;
        if (m_checkAgainst.empty()) {
            note = m_libraries.empty() ? "There is no Animation Library in the project. Create one (+ Add > Animation), put the clips in it, then choose it above."
                                    : "Choose an animation library above to pick and play the clips; the rings and arrows show where the pair has to stand.";
        } else if (LibraryClips().empty()) {
            note = m_checkAgainst + " has no clips yet. Put the attacker's and the victim's clips in it, then pick them above.";
        } else if (!m_previewClips[0] || !m_previewClips[1]) {
            note = std::string("Could not load the clip of the ") + (!m_previewClips[0] ? "attacker" : "victim") + " from " + m_checkAgainst + ".";
        } else {
            note = "Row " + row->id + ": attacker orange, victim blue. Ring: where each must stand (green when within the tolerance).";
        }
        m_previewNote.Text(note);
    }
    const auto now = std::chrono::steady_clock::now();
    const double dt = m_ticked ? std::min(0.25, std::chrono::duration<double>(now - m_lastTick).count()) : 0.0;
    m_lastTick = now;
    m_ticked = true;
    double duration = 0.0;
    for (const auto& clip : m_previewClips) {
        duration = clip ? std::max(duration, clip->Duration()) : duration;
    }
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
    char buffer[64];
    std::snprintf(buffer, sizeof(buffer), "%.2f / %.2f s", m_time, duration);
    m_clock.Text(buffer);
    m_playButton.Icon(m_playing ? "pause" : "play");
    const TakedownAlignment alignment = AlignTakedown(*row, m_attacker, m_victim);
    if (m_previewTicks == 3 || m_previewTicks == 30) {
        const float cx = (m_attacker.position.x + m_victim.position.x) * 0.5F;
        const float cz = (m_attacker.position.z + m_victim.position.z) * 0.5F;
        const float span = std::max(2.0F, std::hypot(m_attacker.position.x - m_victim.position.x, m_attacker.position.z - m_victim.position.z));
        m_view.Frame(cx, 0.5F, cz, std::max(1.2F, span * 0.75F));
    }
    ++m_previewTicks;
    static_cast<void>(alignment);
    m_view.SetBones(PreviewBones(*row));
}

// ------------------------------------------------------------------------------------------------ the project

std::vector<std::string> LegacyInteractionEditor::ProjectLibraries() const {
    std::vector<std::string> paths;
    for (const ae::ProjectFile& file : ae::ListAssets(AE_ASSET_KIND_ANIMATION_LIBRARY)) {
        paths.push_back(file.path);
    }
    std::ranges::sort(paths);
    return paths;
}

std::vector<std::string> LegacyInteractionEditor::LibraryClips() const {
    std::vector<std::string> names;
    if (m_checkAgainst.empty()) {
        return names;
    }
    for (const ClipName& clip : ReadLibraryClipNames(m_checkAgainst)) {
        names.push_back(clip.name);
    }
    return names;
}

// ------------------------------------------------------------------------------------------------ saving and closing

void LegacyInteractionEditor::Save() {
    const DocumentResult result = m_document.Save();
    Changed();
    SetStatus(result.IsOk() ? "Saved." : result.message, !result.IsOk());
}

void LegacyInteractionEditor::RequestClose(std::function<void()> onClosed) {
    if (m_closeAsked) {
        return;
    }
    if (!m_document.IsDirty()) {
        onClosed();
        return;
    }
    m_closeAsked = true;
    m_onClosed = std::move(onClosed);
    const std::weak_ptr<LegacyInteractionEditor> weak = weak_from_this();
    ae::Widget content = ae::Label("This interaction set has unsaved changes.");
    content.Padding(8.0);
    std::vector<ae::DialogButton> buttons;
    buttons.push_back({"Cancel", false, Guard(weak, [](LegacyInteractionEditor& self) { self.m_closeAsked = false; })});
    buttons.push_back({"Don't Save", false, Guard(weak, [](LegacyInteractionEditor& self) {
                           self.m_closeAsked = false;
                           if (self.m_onClosed) {
                               self.m_onClosed();
                           }
                       })});
    buttons.push_back({"Save", true, Guard(weak, [](LegacyInteractionEditor& self) {
                           self.m_closeAsked = false;
                           self.Save();
                           if (!self.m_document.IsDirty() && self.m_onClosed) {
                               self.m_onClosed();
                           }
                       })});
    ae::ShowDialog("Close Interaction", content, std::move(buttons), 420.0F);
}

} // namespace AE::PoseDrive
