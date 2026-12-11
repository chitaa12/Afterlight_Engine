// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "posedrive_environment_editor.h"

#include "posedrive_compact_workbench.h"
#include "posedrive_editor_io.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string_view>
#include <type_traits>
#include <utility>

namespace AE::PoseDrive {

namespace {

constexpr float kDegreesPerRadian = 57.29577951F;
constexpr float kRadiansPerDegree = 0.01745329252F;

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
    std::snprintf(buffer, sizeof(buffer), "%.4g", value);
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
[[nodiscard]] auto Guard(const std::weak_ptr<EnvironmentEditor>& weak, F fn) {
    return [weak, fn = std::move(fn)](auto&&... args) {
        using Result = std::invoke_result_t<const F&, EnvironmentEditor&, decltype(args)&...>;
        if (const std::shared_ptr<EnvironmentEditor> self = weak.lock()) {
            return fn(*self, args...);
        }
        if constexpr (!std::is_void_v<Result>) {
            return Result{};
        }
    };
}

/// One distance of the profile: where it is kept and what it means.
struct DistanceRow final {
    const char* name;
    float ProbeSettings::*probe;
    float ShapeSettings::*shape;
    const char* meaning;
};

constexpr DistanceRow kDistances[] = {
    {"probe.stepUp", &ProbeSettings::stepUp, nullptr, "Metres the rays start above the feet, so a step under the feet is still found"},
    {"probe.groundRange", &ProbeSettings::groundRange, nullptr, "How far below the feet the ground is looked for"},
    {"probe.waistHeight", &ProbeSettings::waistHeight, nullptr, "Height of the forward ray: a wall is what stands at this height"},
    {"probe.wallRange", &ProbeSettings::wallRange, nullptr, "How far ahead the wall is looked for"},
    {"probe.maxObstacleHeight", &ProbeSettings::maxObstacleHeight, nullptr, "The tallest obstacle measured; taller reads as this"},
    {"probe.ceilingRange", &ProbeSettings::ceilingRange, nullptr, "How far up the ceiling is looked for"},
    {"probe.ledgeDistance", &ProbeSettings::ledgeDistance, nullptr, "How far ahead the ground is checked for a drop"},
    {"probe.ledgeRange", &ProbeSettings::ledgeRange, nullptr, "How far below that the drop is followed"},
    {"probe.sideRange", &ProbeSettings::sideRange, nullptr, "How far to each side a wall is looked for"},
    {"shape.faceRange", nullptr, &ShapeSettings::faceRange, "How far ahead the face of an obstacle is looked for"},
    {"shape.maxHeight", nullptr, &ShapeSettings::maxHeight, "The tallest obstacle measured; one that reaches this reads as taller than the scan"},
    {"shape.maxDepth", nullptr, &ShapeSettings::maxDepth, "How far behind the face the top is followed"},
    {"shape.maxWidth", nullptr, &ShapeSettings::maxWidth, "How far to each side of the character the face is followed"},
    {"shape.step", nullptr, &ShapeSettings::step, "Metres between the columns and side steps of the scans"},
    {"shape.topTolerance", nullptr, &ShapeSettings::topTolerance, "How much the top may change between columns and still be the same top"},
    {"shape.landingRange", nullptr, &ShapeSettings::landingRange, "How far the ground behind the obstacle is followed for room to land"},
    {"shape.levelTolerance", nullptr, &ShapeSettings::levelTolerance, "How much the ground may change between columns and still be level"},
    {"shape.clearanceRange", nullptr, &ShapeSettings::clearanceRange, "How far above the top the ceiling is looked for"},
    {"shape.gapRange", nullptr, &ShapeSettings::gapRange, "How far ahead the ground is followed for a gap"},
    {"shape.gapDepthRange", nullptr, &ShapeSettings::gapDepthRange, "How far below the feet the ground is looked for in a gap"},
    {"shape.gapMinimumDrop", nullptr, &ShapeSettings::gapMinimumDrop, "How far the ground must fall to count as a gap"},
    {"shape.stepUp", nullptr, &ShapeSettings::stepUp, "Metres above the feet the shape's ground rays start"},
};
constexpr int kDistanceCount = static_cast<int>(sizeof(kDistances) / sizeof(kDistances[0]));
/// The last row of the table is the list of face heights.
constexpr int kFaceHeightsRow = kDistanceCount;

[[nodiscard]] std::string FaceHeightsText(const std::vector<float>& heights) {
    std::string text;
    for (std::size_t i = 0U; i < heights.size(); ++i) {
        text += (i == 0U ? "" : ", ") + FormatNumber(heights[i]);
    }
    return text;
}

} // namespace

EnvironmentEditor::EnvironmentEditor(std::string path) : m_path(std::move(path)), m_document(MakeEditorIo()) {}

EnvironmentEditor::~EnvironmentEditor() = default;

bool EnvironmentEditor::Start() {
    const DocumentResult result = m_document.Open(PathFromUtf8(m_path));
    if (!result.IsOk()) {
        m_error = result.message;
        return false;
    }
    return true;
}

float EnvironmentEditor::TestHeading() const noexcept {
    return m_headingDegrees * kRadiansPerDegree;
}

// ------------------------------------------------------------------------------------------------ widgets

ae::Widget EnvironmentEditor::Toolbar() {
    return BuildToolbar();
}

ae::Widget EnvironmentEditor::Body(const bool toolbar) {
    ae::Widget window = ae::VBox();
    if (toolbar) {
        ae::Widget bar = ae::Panel();
        bar.Add(BuildToolbar());
        window.Add(bar);
    }
    if constexpr (kCompactPoseWorkbench) {
        window.Add(CompactPoseWorkbench({
            {"Distances", BuildDistancesPane()},
            {"Scene", BuildViewPane()},
            {"Boxes", BuildBoxesPane()},
            {"Test", BuildTestPane()},
            {"Problems", BuildProblemsPane()},
        }), ae::Slot::Fill());
    } else {
        ae::Widget top = ae::SplitH();
        top.Add(ae::Panel().Add(BuildDistancesPane()), ae::Slot::Pane(0.0F, 380.0F).Stretch(1.0F));
        top.Add(ae::Panel().Add(BuildViewPane()), ae::Slot::Pane(0.0F, 420.0F).Stretch(1.0F));
        top.Add(ae::Panel().Add(BuildBoxesPane()), ae::Slot::Pane(360.0F, 260.0F));
        ae::Widget bottom = ae::SplitH();
        bottom.Add(ae::Panel().Add(BuildTestPane()), ae::Slot::Pane(0.0F, 300.0F).Stretch(1.0F));
        bottom.Add(ae::Panel().Add(BuildProblemsPane()), ae::Slot::Pane(0.0F, 300.0F).Stretch(1.0F));
        ae::Widget body = ae::SplitV();
        body.Add(top, ae::Slot::Pane(0.0F, 300.0F).Stretch(1.0F));
        body.Add(bottom, ae::Slot::Pane(250.0F, 160.0F));
        window.Add(body, ae::Slot::Fill());
    }

    m_status = Dim("");
    ae::Widget footer = ae::HBox(8.0);
    footer.Add(m_status, ae::Slot::Aligned(AE_ALIGN_FILL, AE_ALIGN_CENTER).Stretch(1.0F).Margin(8.0F, 2.0F, 8.0F, 2.0F));
    window.Add(footer);
    m_shownRevision = 0U;
    return window;
}

ae::Widget EnvironmentEditor::BuildToolbar() {
    const std::weak_ptr<EnvironmentEditor> weak = weak_from_this();
    ae::Widget row = ae::HBox(4.0);
    row.Padding(4.0);
    m_saveButton = ae::ToolButton("save", "Save the environment profile", "Save");
    m_saveButton.OnClick(Guard(weak, [](EnvironmentEditor& self) { self.Save(); }));
    row.Add(m_saveButton, Centre());
    m_undoButton = ae::ToolButton("undo", "Undo the last edit");
    m_undoButton.OnClick(Guard(weak, [](EnvironmentEditor& self) {
        if (self.m_document.Undo()) {
            self.Changed();
        }
    }));
    row.Add(m_undoButton, Centre());
    m_redoButton = ae::ToolButton("redo", "Redo");
    m_redoButton.OnClick(Guard(weak, [](EnvironmentEditor& self) {
        if (self.m_document.Redo()) {
            self.Changed();
        }
    }));
    row.Add(m_redoButton, Centre());
    ae::Widget add = ae::ToolButton("plus", "Add a box to the test scene", "Box");
    add.OnClick(Guard(weak, [](EnvironmentEditor& self) { self.BoxDialog(-1); }));
    row.Add(add, Centre());
    return row;
}

ae::Widget EnvironmentEditor::BuildDistancesPane() {
    const std::weak_ptr<EnvironmentEditor> weak = weak_from_this();
    ae::Widget column = ae::VBox(4.0);
    column.Padding(8.0);
    column.Add(Heading("Distances"));
    column.Add(Dim("Metres. A node that names this profile takes all of them; its own settings win. Click a value to change it."));
    m_distances.Columns({{"name", "Setting", 170.0F, 90.0F, AE_ALIGN_START},
                         {"value", "Value", 90.0F, 50.0F, AE_ALIGN_START},
                         {"meaning", "Meaning", 420.0F, 100.0F, AE_ALIGN_START}});
    m_distances.Cells(Guard(weak, [](EnvironmentEditor& self, const int row, const int col) -> std::string {
        const EnvironmentProfile& profile = self.m_document.Profile();
        if (row == kFaceHeightsRow) {
            return col == 0 ? "shape.faceHeights"
                            : (col == 1 ? FaceHeightsText(profile.shape.faceHeights) : "Heights of the forward rays that look for the face of an obstacle");
        }
        if (row < 0 || row >= kDistanceCount) {
            return {};
        }
        const DistanceRow& entry = kDistances[row];
        if (col == 0) {
            return entry.name;
        }
        if (col == 1) {
            return FormatNumber(entry.probe != nullptr ? profile.probe.*(entry.probe) : profile.shape.*(entry.shape));
        }
        return entry.meaning;
    }));
    m_distances.Sortable(false);
    m_distances.OnCellClick(Guard(weak, [](EnvironmentEditor& self, const ae::Event& event) { self.DistanceClicked(event.row); }));
    column.Add(m_distances, ae::Slot::Fill());
    return column;
}

ae::Widget EnvironmentEditor::BuildViewPane() {
    ae::Widget column = ae::VBox(4.0);
    column.Padding(8.0);
    column.Add(Heading("Test scene"));
    column.Add(Dim("The boxes (grey), the test character (blue) and the rays: green hit, red reached their range, yellow the shape probes."));
    if (m_view) {
        column.Add(m_view.GetWidget(), ae::Slot::Fill());
    } else {
        column.Add(Dim("This editor has no 3D view; the numbers below still measure the scene."), ae::Slot::Fill());
    }
    return column;
}

ae::Widget EnvironmentEditor::BuildBoxesPane() {
    const std::weak_ptr<EnvironmentEditor> weak = weak_from_this();
    ae::Widget column = ae::VBox(4.0);
    column.Padding(8.0);
    ae::Widget header = ae::HBox(4.0);
    header.Add(Heading("Boxes"), ae::Slot::Aligned(AE_ALIGN_FILL, AE_ALIGN_CENTER).Stretch(1.0F));
    ae::Widget add = ae::ToolButton("plus", "Add a box", "Box");
    add.OnClick(Guard(weak, [](EnvironmentEditor& self) { self.BoxDialog(-1); }));
    header.Add(add, Centre());
    column.Add(header);
    column.Add(Dim("What the probes can hit: a floor, walls, steps. Place and size in metres, turn in degrees."));
    m_boxes.Columns({{"id", "Box", 80.0F, 50.0F, AE_ALIGN_START},
                     {"center", "Middle", 130.0F, 60.0F, AE_ALIGN_START},
                     {"size", "Size", 130.0F, 60.0F, AE_ALIGN_START},
                     {"yaw", "Turn", 50.0F, 40.0F, AE_ALIGN_END}});
    m_boxes.Cells(Guard(weak, [](EnvironmentEditor& self, const int row, const int col) -> std::string {
        const auto& scene = self.m_document.Profile().scene;
        if (row < 0 || row >= static_cast<int>(scene.size())) {
            return {};
        }
        const SceneBox& box = scene[static_cast<std::size_t>(row)];
        const auto triple = [](const Math::Vector3& v) { return FormatNumber(v.x) + ", " + FormatNumber(v.y) + ", " + FormatNumber(v.z); };
        switch (col) {
        case 0: return box.id;
        case 1: return triple(box.center);
        case 2: return triple(box.size);
        default: return FormatNumber(box.yaw * kDegreesPerRadian);
        }
    }));
    m_boxes.Sortable(false);
    m_boxes.OnCellClick(Guard(weak, [](EnvironmentEditor& self, const ae::Event& event) { self.BoxClicked(event.row, event.x, event.y); }));
    m_boxes.OnContext(Guard(weak, [](EnvironmentEditor& self, const ae::Event& event) { self.ShowBoxMenu(event.row, event.x, event.y); }));
    column.Add(m_boxes, ae::Slot::Fill());
    return column;
}

ae::Widget EnvironmentEditor::BuildTestPane() {
    const std::weak_ptr<EnvironmentEditor> weak = weak_from_this();
    ae::Widget column = ae::VBox(4.0);
    column.Padding(8.0);
    column.Add(Heading("Test character"));
    const auto field = [&weak](const float initial, const char* hint, float EnvironmentEditor::*member) {
        ae::Widget input = ae::TextInput(FormatNumber(initial), hint);
        input.OnChanged(Guard(weak, [member](EnvironmentEditor& self, const ae::Event& event) {
            float value = 0.0F;
            if (ParseFloat(event.text, value)) {
                self.*member = value;
                self.m_testStale = true;
            }
        }));
        return input;
    };
    ae::Widget place = ae::HBox(6.0);
    place.Add(field(m_x, "x", &EnvironmentEditor::m_x), ae::Slot::Fill().Stretch(1.0F));
    place.Add(field(m_y, "y", &EnvironmentEditor::m_y), ae::Slot::Fill().Stretch(1.0F));
    place.Add(field(m_z, "z", &EnvironmentEditor::m_z), ae::Slot::Fill().Stretch(1.0F));
    column.Add(Row("Feet at (x y z)", place, "Where the test character stands, in metres"));
    column.Add(Row("Facing (degrees)", field(m_headingDegrees, "0 looks along +Z", &EnvironmentEditor::m_headingDegrees),
                   "0 along +Z, positive toward +X"));
    m_measured.Columns({{"name", "Number", 170.0F, 90.0F, AE_ALIGN_START}, {"value", "Measured", 90.0F, 50.0F, AE_ALIGN_END}});
    m_measured.Cells(Guard(weak, [](EnvironmentEditor& self, const int row, const int col) -> std::string {
        if (row < 0 || row >= static_cast<int>(self.m_numbers.size())) {
            return {};
        }
        const MeasuredNumber& number = self.m_numbers[static_cast<std::size_t>(row)];
        return col == 0 ? number.name : FormatNumber(number.value);
    }));
    m_measured.Sortable(false);
    column.Add(m_measured, ae::Slot::Fill());
    return column;
}

ae::Widget EnvironmentEditor::BuildProblemsPane() {
    const std::weak_ptr<EnvironmentEditor> weak = weak_from_this();
    ae::Widget column = ae::VBox(4.0);
    column.Padding(8.0);
    column.Add(Heading("Problems"));
    m_problemSummary = Dim("");
    column.Add(m_problemSummary);
    m_problems.Columns({{"problem", "What", 640.0F, 120.0F, AE_ALIGN_START}});
    m_problems.Cells(Guard(weak, [](EnvironmentEditor& self, const int row, const int) -> std::string {
        if (row < 0 || row >= static_cast<int>(self.m_problemList.size())) {
            return {};
        }
        return self.m_problemList[static_cast<std::size_t>(row)];
    }));
    m_problems.Sortable(false);
    column.Add(m_problems, ae::Slot::Fill());
    return column;
}

std::vector<ae::MenuItem> EnvironmentEditor::Menus() {
    const std::weak_ptr<EnvironmentEditor> weak = weak_from_this();
    std::vector<ae::MenuItem> menus;
    menus.push_back(ae::MenuItem::Submenu(
        "File", {ae::MenuItem::Item("Save", Guard(weak, [](EnvironmentEditor& self) { self.Save(); }), "Ctrl+S", "save")}));
    menus.push_back(ae::MenuItem::Submenu(
        "Edit", {ae::MenuItem::Item("Undo", Guard(weak, [](EnvironmentEditor& self) {
                     if (self.m_document.Undo()) {
                         self.Changed();
                     }
                 }), "Ctrl+Z", "undo"),
                 ae::MenuItem::Item("Redo", Guard(weak, [](EnvironmentEditor& self) {
                     if (self.m_document.Redo()) {
                         self.Changed();
                     }
                 }), "Ctrl+Y", "redo"),
                 ae::MenuItem::Sep(),
                 ae::MenuItem::Item("Add a box...", Guard(weak, [](EnvironmentEditor& self) { self.BoxDialog(-1); }), "", "plus")}));
    menus.push_back(ae::MenuItem::Submenu(
        "Help", {ae::MenuItem::Item("An environment profile is how far a character's probes look.", {}).Disabled(),
                 ae::MenuItem::Item("A node that names it takes all the distances; the test scene tries them without a game.", {}).Disabled()}));
    return menus;
}

// ------------------------------------------------------------------------------------------------ frame

void EnvironmentEditor::Frame() {
    Refresh();
    if (m_document.IsDirty() != m_shownDirty) {
        m_shownDirty = m_document.IsDirty();
        if (m_onDirty) {
            m_onDirty(m_shownDirty);
        }
    }
}

void EnvironmentEditor::SetStatus(const std::string& text, const bool problem) {
    if (m_status) {
        m_status.Text(text).Color(problem ? "error" : "dim");
    }
}

void EnvironmentEditor::Report(const std::string& refusal) {
    if (refusal.empty()) {
        Changed();
        SetStatus({});
    } else {
        SetStatus(refusal, true);
    }
}

void EnvironmentEditor::Refresh() {
    m_saveButton.Enabled(m_document.IsDirty());
    m_undoButton.Enabled(m_document.CanUndo());
    m_redoButton.Enabled(m_document.CanRedo());
    if (m_shownRevision == m_revision && !m_testStale) {
        return;
    }
    const bool documentChanged = m_shownRevision != m_revision;
    m_shownRevision = m_revision;
    m_testStale = false;
    if (documentChanged) {
        m_problemList = m_document.Problems();
        m_problems.Rows(static_cast<int>(m_problemList.size())).Refresh();
        m_problemSummary.Text(m_problemList.empty() ? "No problems." : std::to_string(m_problemList.size()) + " to look at.");
        m_distances.Rows(kDistanceCount + 1).Refresh();
        m_boxes.Rows(static_cast<int>(m_document.Profile().scene.size())).Refresh();
    }
    m_numbers = EnvironmentDocument::Numbers(m_document.Measure(TestPosition(), TestHeading()));
    m_measured.Rows(static_cast<int>(m_numbers.size())).Refresh();
    if (m_view) {
        std::vector<AeViewBone> bones;
        for (const ViewSegment& segment : m_document.Segments(TestPosition(), TestHeading())) {
            AeViewBone bone{};
            bone.head[0] = segment.from.x;
            bone.head[1] = segment.from.y;
            bone.head[2] = segment.from.z;
            bone.tail[0] = segment.to.x;
            bone.tail[1] = segment.to.y;
            bone.tail[2] = segment.to.z;
            bone.hasColor = 1;
            bone.color[0] = segment.color.x;
            bone.color[1] = segment.color.y;
            bone.color[2] = segment.color.z;
            bones.push_back(bone);
        }
        m_view.SetBones(bones);
        if (!m_framed) {
            m_framed = true;
            m_view.Frame(m_x, m_y + 1.0F, m_z + 1.5F, 6.0F);
        }
    }
}

// ------------------------------------------------------------------------------------------------ the tables

void EnvironmentEditor::DistanceClicked(const int row) {
    const std::weak_ptr<EnvironmentEditor> weak = weak_from_this();
    const EnvironmentProfile& profile = m_document.Profile();
    if (row == kFaceHeightsRow) {
        AskText("Face heights", "Heights (m)", FaceHeightsText(profile.shape.faceHeights), "Set", [weak](const std::string& text) {
            const auto editor = weak.lock();
            if (!editor) {
                return;
            }
            ShapeSettings shape = editor->m_document.Profile().shape;
            shape.faceHeights.clear();
            std::size_t at = 0U;
            while (at <= text.size()) {
                const std::size_t end = std::min(text.find(',', at), text.size());
                float height = 0.0F;
                if (!ParseFloat(text.substr(at, end - at), height)) {
                    editor->SetStatus("The heights are a comma separated list of numbers.", true);
                    return;
                }
                shape.faceHeights.push_back(height);
                at = end + 1U;
            }
            editor->Report(editor->m_document.SetShape(shape));
        });
        return;
    }
    if (row < 0 || row >= kDistanceCount) {
        return;
    }
    const DistanceRow& entry = kDistances[row];
    const float current = entry.probe != nullptr ? profile.probe.*(entry.probe) : profile.shape.*(entry.shape);
    AskText(entry.name, "Metres", FormatNumber(current), "Set", [weak, row](const std::string& text) {
        const auto editor = weak.lock();
        if (!editor) {
            return;
        }
        float value = 0.0F;
        if (!ParseFloat(text, value)) {
            editor->SetStatus("That is not a number.", true);
            return;
        }
        const DistanceRow& changed = kDistances[row];
        if (changed.probe != nullptr) {
            ProbeSettings probe = editor->m_document.Profile().probe;
            probe.*(changed.probe) = value;
            editor->Report(editor->m_document.SetProbe(probe));
        } else {
            ShapeSettings shape = editor->m_document.Profile().shape;
            shape.*(changed.shape) = value;
            editor->Report(editor->m_document.SetShape(shape));
        }
    });
}

void EnvironmentEditor::BoxClicked(const int row, const float x, const float y) {
    ShowBoxMenu(row, x, y);
}

void EnvironmentEditor::ShowBoxMenu(const int row, const float x, const float y) {
    const auto& scene = m_document.Profile().scene;
    if (row < 0 || row >= static_cast<int>(scene.size())) {
        return;
    }
    const std::weak_ptr<EnvironmentEditor> weak = weak_from_this();
    const std::size_t index = static_cast<std::size_t>(row);
    std::vector<ae::MenuItem> items;
    items.push_back(ae::MenuItem::Item("Edit...", Guard(weak, [row](EnvironmentEditor& self) { self.BoxDialog(row); }), "", "settings"));
    items.push_back(ae::MenuItem::Item("Duplicate", Guard(weak, [index](EnvironmentEditor& self) { self.Report(self.m_document.DuplicateBox(index)); }), "", "duplicate"));
    items.push_back(ae::MenuItem::Sep());
    items.push_back(ae::MenuItem::Item("Remove", Guard(weak, [index](EnvironmentEditor& self) { self.Report(self.m_document.RemoveBox(index)); }), "", "trash"));
    ae::ShowMenu(items, x, y);
}

// ------------------------------------------------------------------------------------------------ dialogs

void EnvironmentEditor::AskText(const std::string& title, const std::string& label, const std::string& initial, const std::string& accept,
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

void EnvironmentEditor::BoxDialog(const int index) {
    const auto& scene = m_document.Profile().scene;
    if (index >= static_cast<int>(scene.size())) {
        return;
    }
    SceneBox current{"", {0.0F, 0.5F, 2.0F}, {1.0F, 1.0F, 1.0F}, 0.0F};
    if (index >= 0) {
        current = scene[static_cast<std::size_t>(index)];
    }
    const ae::Widget name = ae::TextInput(current.id, "empty: a name is chosen");
    const auto triple = [](const Math::Vector3& v) { return std::vector<ae::Widget>{ae::TextInput(FormatNumber(v.x), "x"), ae::TextInput(FormatNumber(v.y), "y"), ae::TextInput(FormatNumber(v.z), "z")}; };
    const std::vector<ae::Widget> center = triple(current.center);
    const std::vector<ae::Widget> size = triple(current.size);
    const ae::Widget yaw = ae::TextInput(FormatNumber(current.yaw * kDegreesPerRadian), "degrees");
    const auto line = [](const std::vector<ae::Widget>& fields) {
        ae::Widget row = ae::HBox(6.0);
        for (const ae::Widget& field : fields) {
            row.Add(field, ae::Slot::Fill().Stretch(1.0F));
        }
        return row;
    };
    ae::Widget form = ae::VBox(6.0);
    form.Padding(8.0);
    form.Add(Row("Name", name));
    form.Add(Row("Middle (x y z)", line(center), "The middle of the box, in metres; y is the height of its middle"));
    form.Add(Row("Size (x y z)", line(size), "The whole size of the box on each axis, in metres, before it is turned"));
    form.Add(Row("Turn (degrees)", yaw, "About the vertical, 0 along +Z, positive toward +X"));
    const std::weak_ptr<EnvironmentEditor> weak = weak_from_this();
    ae::ShowDialog(index >= 0 ? "Edit Box" : "Add Box", form,
                   {{"Cancel", false, {}},
                    {index >= 0 ? "Apply" : "Add", true, Guard(weak, [index, name, center, size, yaw](EnvironmentEditor& self) {
                         SceneBox box;
                         box.id = Trim(name.GetText());
                         float values[7] = {};
                         const ae::Widget* fields[7] = {&center[0], &center[1], &center[2], &size[0], &size[1], &size[2], &yaw};
                         for (int i = 0; i < 7; ++i) {
                             if (!ParseFloat(fields[i]->GetText(), values[i])) {
                                 self.SetStatus("The place, size and turn are numbers.", true);
                                 return;
                             }
                         }
                         box.center = Math::Vector3{values[0], values[1], values[2]};
                         box.size = Math::Vector3{values[3], values[4], values[5]};
                         box.yaw = values[6] * kRadiansPerDegree;
                         self.Report(index >= 0 ? self.m_document.UpdateBox(static_cast<std::size_t>(index), box) : self.m_document.AddBox(box));
                     })}},
                   480.0F);
}

// ------------------------------------------------------------------------------------------------ saving and closing

void EnvironmentEditor::Save() {
    const DocumentResult result = m_document.Save();
    Changed();
    SetStatus(result.IsOk() ? "Saved." : result.message, !result.IsOk());
}

void EnvironmentEditor::RequestClose(std::function<void()> onClosed) {
    if (m_closeAsked) {
        return;
    }
    if (!m_document.IsDirty()) {
        onClosed();
        return;
    }
    m_closeAsked = true;
    m_onClosed = std::move(onClosed);
    const std::weak_ptr<EnvironmentEditor> weak = weak_from_this();
    ae::Widget content = ae::Label("This environment profile has unsaved changes.");
    content.Padding(8.0);
    std::vector<ae::DialogButton> buttons;
    buttons.push_back({"Cancel", false, Guard(weak, [](EnvironmentEditor& self) { self.m_closeAsked = false; })});
    buttons.push_back({"Don't Save", false, Guard(weak, [](EnvironmentEditor& self) {
                           self.m_closeAsked = false;
                           if (self.m_onClosed) {
                               self.m_onClosed();
                           }
                       })});
    buttons.push_back({"Save", true, Guard(weak, [](EnvironmentEditor& self) {
                           self.m_closeAsked = false;
                           self.Save();
                           if (!self.m_document.IsDirty() && self.m_onClosed) {
                               self.m_onClosed();
                           }
                       })});
    ae::ShowDialog("Close Environment Profile", content, std::move(buttons), 420.0F);
}

} // namespace AE::PoseDrive
