// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "posedrive_router_editor.h"

#include "posedrive_compact_workbench.h"
#include "posedrive_editor_io.h"
#include "posedrive_pose_search_editor.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <set>
#include <string_view>
#include <type_traits>
#include <utility>

namespace AE::PoseDrive {

namespace {

constexpr std::size_t kFillRowLimit = 256U;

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

[[nodiscard]] std::string FormatNumber(const double value) {
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%g", value);
    return buffer;
}

[[nodiscard]] std::string Join(const std::vector<std::string>& values, const std::string& separator) {
    std::string out;
    for (std::size_t i = 0U; i < values.size(); ++i) {
        out += (i == 0U ? "" : separator) + values[i];
    }
    return out;
}

[[nodiscard]] const char* KindName(const RouterInputKind kind) {
    switch (kind) {
    case RouterInputKind::Enum: return "enum";
    case RouterInputKind::Number: return "number";
    case RouterInputKind::Flag: return "flag";
    }
    return "";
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

[[nodiscard]] ae::Widget Row(const std::string& name, const ae::Widget& widget, const std::string& tooltip = {},
                             const double labelWidth = 110.0) {
    ae::Widget row = ae::HBox(8.0);
    ae::Widget label = ae::Label(name);
    label.FixedWidth(labelWidth).Color("dim");
    if (!tooltip.empty()) {
        label.Tooltip(tooltip);
    }
    row.Add(label, Centre());
    row.Add(widget, ae::Slot::Fill().Stretch(1.0F));
    return row;
}

/// A weak reference to `self`: a callback made with it does nothing once the editor is gone.
template <class F>
[[nodiscard]] auto Guard(const std::weak_ptr<RouterEditor>& weak, F fn) {
    return [weak, fn = std::move(fn)](auto&&... args) {
        using Result = std::invoke_result_t<const F&, RouterEditor&, decltype(args)&...>;
        if (const std::shared_ptr<RouterEditor> self = weak.lock()) {
            return fn(*self, args...);
        }
        if constexpr (!std::is_void_v<Result>) {
            return Result{};
        }
    };
}

[[nodiscard]] std::string ContentPath(const std::string& relative) {
    return ae::ContentRoot() + "/" + relative;
}

[[nodiscard]] std::string DescribeCell(const RouterCell& cell) {
    switch (cell.op) {
    case RouterCellOp::Any: return "any";
    case RouterCellOp::Is: return cell.names.empty() ? "" : cell.names.front();
    case RouterCellOp::Not: return cell.names.empty() ? "" : "not " + cell.names.front();
    case RouterCellOp::OneOf: return Join(cell.names, " | ");
    case RouterCellOp::NoneOf: return "not " + Join(cell.names, " | ");
    case RouterCellOp::Range: return FormatNumber(cell.min) + " .. " + FormatNumber(cell.max);
    case RouterCellOp::Outside: return "outside " + FormatNumber(cell.min) + " .. " + FormatNumber(cell.max);
    }
    return {};
}

/// What the table's columns are built from: a change of the inputs rebuilds them.
[[nodiscard]] std::string StructureOf(const Router& router) {
    std::string key;
    for (const RouterInput& input : router.inputs) {
        key += input.name + ":" + KindName(input.kind);
        for (const RouterValue& value : input.values) {
            key += "," + value.name + "=" + FormatNumber(value.value);
        }
        key += ";";
    }
    return key;
}

} // namespace

RouterEditor::RouterEditor(std::string path) : m_path(std::move(path)), m_document(MakeEditorIo()) {}

RouterEditor::~RouterEditor() = default;

bool RouterEditor::Start() {
    const DocumentResult result = m_document.Open(PathFromUtf8(m_path));
    if (!result.IsOk()) {
        m_error = result.message;
        return false;
    }
    return true;
}

// ------------------------------------------------------------------------------------------------ widgets

ae::Widget RouterEditor::Toolbar() {
    return BuildToolbar();
}

ae::Widget RouterEditor::Body(const bool toolbar) {
    ae::Widget window = ae::VBox();
    if (toolbar) {
        ae::Widget bar = ae::Panel();
        bar.Add(BuildToolbar());
        window.Add(bar);
    }
    if constexpr (kCompactPoseWorkbench) {
        window.Add(CompactPoseWorkbench({
            {"Routes", BuildRoutesPane()},
            {"Inputs", BuildInputsPane()},
            {"Test", CompactPoseForm(BuildTestPane())},
            {"Problems", BuildProblemsPane()},
        }), ae::Slot::Fill());
    } else {
        ae::Widget top = ae::SplitH();
        top.Add(ae::Panel().Add(BuildRoutesPane()), ae::Slot::Pane(0.0F, 420.0F).Stretch(1.0F));
        top.Add(ae::Panel().Add(BuildInputsPane()), ae::Slot::Pane(380.0F, 260.0F));
        ae::Widget bottom = ae::SplitH();
        bottom.Add(ae::Panel().Add(ae::Scroll().Add(BuildTestPane())), ae::Slot::Pane(0.0F, 300.0F).Stretch(1.0F));
        bottom.Add(ae::Panel().Add(BuildProblemsPane()), ae::Slot::Pane(0.0F, 300.0F).Stretch(1.0F));
        ae::Widget body = ae::SplitV();
        body.Add(top, ae::Slot::Pane(0.0F, 220.0F).Stretch(1.0F));
        body.Add(bottom, ae::Slot::Pane(250.0F, 140.0F));
        window.Add(body, ae::Slot::Fill());
    }

    m_status = Dim("");
    ae::Widget footer = ae::HBox(8.0);
    footer.Add(m_status, ae::Slot::Aligned(AE_ALIGN_FILL, AE_ALIGN_CENTER).Stretch(1.0F).Margin(8.0F, 2.0F, 8.0F, 2.0F));
    window.Add(footer);
    m_shownRevision = 0U;
    return window;
}

ae::Widget RouterEditor::BuildToolbar() {
    const std::weak_ptr<RouterEditor> weak = weak_from_this();
    ae::Widget row = ae::HBox(4.0);
    row.Padding(4.0);
    m_saveButton = ae::ToolButton("save", "Save the router", "Save");
    m_saveButton.OnClick(Guard(weak, [](RouterEditor& self) { self.Save(); }));
    row.Add(m_saveButton, Centre());
    m_undoButton = ae::ToolButton("undo", "Undo the last edit");
    m_undoButton.OnClick(Guard(weak, [](RouterEditor& self) {
        if (self.m_document.Undo()) {
            self.Changed();
        }
    }));
    row.Add(m_undoButton, Centre());
    m_redoButton = ae::ToolButton("redo", "Redo");
    m_redoButton.OnClick(Guard(weak, [](RouterEditor& self) {
        if (self.m_document.Redo()) {
            self.Changed();
        }
    }));
    row.Add(m_redoButton, Centre());
    row.Add(ae::Separator(), ae::Slot::Pad(4.0F));
    ae::Widget previewWinner = ae::ToolButton("search", "Open the database selected by the current router test", "Preview Winner");
    previewWinner.OnClick(Guard(weak, [](RouterEditor& self) { self.OpenWinningDatabase(); }));
    row.Add(previewWinner, Centre());
    return row;
}

ae::Widget RouterEditor::BuildRoutesPane() {
    const std::weak_ptr<RouterEditor> weak = weak_from_this();
    ae::Widget column = ae::VBox(4.0);
    column.Padding(8.0);
    ae::Widget header = ae::HBox(4.0);
    header.Add(Heading("Routes"), ae::Slot::Aligned(AE_ALIGN_FILL, AE_ALIGN_CENTER).Stretch(1.0F));
    ae::Widget add = ae::ToolButton("plus", "Add a row at the end of the table", "Row");
    add.OnClick(Guard(weak, [](RouterEditor& self) {
        const auto databases = self.ProjectDatabases();
        const std::string database = databases.empty() ? std::string{} : databases.front();
        if (database.empty()) {
            self.SetStatus("There is no Pose Database in the project to point a row at. Create one, or use Fill... and type a name.", true);
            return;
        }
        self.Report(self.m_document.AddRoute(static_cast<int>(self.m_document.Table().routes.size()) - 1, database, {}));
    }));
    header.Add(add, Centre());
    ae::Widget fill = ae::ToolButton("layers", "Add a row for every combination of some inputs", "Fill...");
    fill.OnClick(Guard(weak, [](RouterEditor& self) { self.FillDialog(); }));
    header.Add(fill, Centre());
    column.Add(header);
    column.Add(Dim(kCompactPoseWorkbench
                       ? "Tap a cell to edit it. Swipe sideways for more columns. The first matching row wins."
                       : "Click a cell to choose what it needs. Rows are tried from the top: the first row that holds decides."));
    m_routesHolder = ae::VBox();
    column.Add(m_routesHolder, ae::Slot::Fill());
    return column;
}

ae::Widget RouterEditor::BuildInputsPane() {
    const std::weak_ptr<RouterEditor> weak = weak_from_this();
    ae::Widget column = ae::VBox(4.0);
    column.Padding(8.0);
    ae::Widget header = ae::HBox(4.0);
    header.Add(Heading("Inputs"), ae::Slot::Aligned(AE_ALIGN_FILL, AE_ALIGN_CENTER).Stretch(1.0F));
    ae::Widget add = ae::ToolButton("plus", "Add an input: a value of the graph that a row can look at", "Input");
    add.OnClick(Guard(weak, [](RouterEditor& self) { self.AddInputDialog(); }));
    header.Add(add, Centre());
    column.Add(header);
    column.Add(Dim("The graph gives each input as a number parameter of the same name."));
    m_inputs.Columns({{"name", "Input", 110.0F, 60.0F, AE_ALIGN_START},
                      {"kind", "Kind", 60.0F, 40.0F, AE_ALIGN_START},
                      {"values", "Values", 200.0F, 60.0F, AE_ALIGN_START}});
    m_inputs.Cells(Guard(weak, [](RouterEditor& self, const int row, const int col) -> std::string {
        const auto& inputs = self.m_document.Table().inputs;
        if (row < 0 || row >= static_cast<int>(inputs.size())) {
            return {};
        }
        const RouterInput& input = inputs[static_cast<std::size_t>(row)];
        if (col == 0) {
            return input.name;
        }
        if (col == 1) {
            return KindName(input.kind);
        }
        std::string values;
        for (const RouterValue& value : input.values) {
            values += (values.empty() ? "" : ", ") + value.name + "=" + FormatNumber(value.value);
        }
        return input.kind == RouterInputKind::Number ? "any number" : values;
    }));
    m_inputs.Sortable(false);
    m_inputs.OnCellClick(Guard(weak, [](RouterEditor& self, const ae::Event& event) { self.ShowInputMenu(event.row, event.x, event.y); }));
    m_inputs.OnContext(Guard(weak, [](RouterEditor& self, const ae::Event& event) { self.ShowInputMenu(event.row, event.x, event.y); }));
    column.Add(m_inputs, ae::Slot::Fill());
    return column;
}

ae::Widget RouterEditor::BuildTestPane() {
    ae::Widget column = ae::VBox(6.0);
    column.Padding(8.0);
    column.Add(Heading("Test"));
    column.Add(Dim("Give the inputs a value to see which row wins. The Test column of the table says why the others did not."));
    m_testRows = ae::VBox(4.0);
    column.Add(m_testRows);
    m_testResult = ae::Label("");
    m_testResult.Font("semibold");
    column.Add(m_testResult);
    return column;
}

ae::Widget RouterEditor::BuildProblemsPane() {
    const std::weak_ptr<RouterEditor> weak = weak_from_this();
    ae::Widget column = ae::VBox(4.0);
    column.Padding(8.0);
    column.Add(Heading("Problems"));
    m_problemSummary = Dim("");
    column.Add(m_problemSummary);
    m_problems.Columns({{"problem", "What", 640.0F, 120.0F, AE_ALIGN_START}});
    m_problems.Cells(Guard(weak, [](RouterEditor& self, const int row, const int) -> std::string {
        if (row < 0 || row >= static_cast<int>(self.m_problemList.size())) {
            return {};
        }
        return self.m_problemList[static_cast<std::size_t>(row)].text;
    }));
    m_problems.Sortable(false);
    column.Add(m_problems, ae::Slot::Fill());
    return column;
}

std::vector<ae::MenuItem> RouterEditor::Menus() {
    const std::weak_ptr<RouterEditor> weak = weak_from_this();
    std::vector<ae::MenuItem> menus;
    menus.push_back(ae::MenuItem::Submenu(
        "File", {ae::MenuItem::Item("Save", Guard(weak, [](RouterEditor& self) { self.Save(); }), "Ctrl+S", "save")}));
    menus.push_back(ae::MenuItem::Submenu(
        "Edit", {ae::MenuItem::Item("Undo", Guard(weak, [](RouterEditor& self) {
                     if (self.m_document.Undo()) {
                         self.Changed();
                     }
                 }), "Ctrl+Z", "undo"),
                 ae::MenuItem::Item("Redo", Guard(weak, [](RouterEditor& self) {
                     if (self.m_document.Redo()) {
                         self.Changed();
                     }
                 }), "Ctrl+Y", "redo"),
                 ae::MenuItem::Sep(),
                 ae::MenuItem::Item("Fill...", Guard(weak, [](RouterEditor& self) { self.FillDialog(); }), "", "layers")}));
    menus.push_back(ae::MenuItem::Submenu(
        "Help", {ae::MenuItem::Item("A Pose Router picks the Pose Database a character searches, from its state.", {}).Disabled(),
                 ae::MenuItem::Item("Each row says what the inputs must be; the first row that holds decides.", {}).Disabled()}));
    return menus;
}

// ------------------------------------------------------------------------------------------------ frame

void RouterEditor::Frame() {
    Refresh();
    if (m_document.IsDirty() != m_shownDirty) {
        m_shownDirty = m_document.IsDirty();
        if (m_onDirty) {
            m_onDirty(m_shownDirty);
        }
    }
}

void RouterEditor::SetStatus(const std::string& text, const bool problem) {
    if (m_status) {
        m_status.Text(text).Color(problem ? "error" : "dim");
    }
}

void RouterEditor::Report(const std::string& refusal) {
    if (refusal.empty()) {
        Changed();
        SetStatus({});
    } else {
        SetStatus(refusal, true);
    }
}

void RouterEditor::Refresh() {
    m_saveButton.Enabled(m_document.IsDirty());
    m_undoButton.Enabled(m_document.CanUndo());
    m_redoButton.Enabled(m_document.CanRedo());
    if (m_shownRevision == m_revision && !m_testStale) {
        return;
    }
    if (m_shownRevision != m_revision) {
        m_shownRevision = m_revision;
        const std::string structure = StructureOf(m_document.Table());
        if (structure != m_structure || !m_routes) {
            m_structure = structure;
            RebuildRoutesTable();
            RebuildTestStrip();
        }
        LoadProjectRouters();
        m_problemList = m_document.Problems();
        m_problems.Rows(static_cast<int>(m_problemList.size())).Refresh();
        m_problemSummary.Text(m_problemList.empty() ? "No problems: every row can be reached and every combination is accepted."
                                                    : std::to_string(m_problemList.size()) + " to look at.");
        m_inputs.Rows(static_cast<int>(m_document.Table().inputs.size())).Refresh();
    }
    m_testStale = false;
    RunTest();
    m_routes.Rows(static_cast<int>(m_document.Table().routes.size())).Refresh();
}

void RouterEditor::RebuildRoutesTable() {
    const std::weak_ptr<RouterEditor> weak = weak_from_this();
    m_routesHolder.Clear();
    m_routes = ae::Table{};
    std::vector<ae::Table::Column> columns;
    columns.push_back({"row", "Row", 110.0F, 60.0F, AE_ALIGN_START});
    for (const RouterInput& input : m_document.Table().inputs) {
        columns.push_back({input.name, input.name, 130.0F, 60.0F, AE_ALIGN_START});
    }
    columns.push_back({"use", "Searches", 170.0F, 80.0F, AE_ALIGN_START});
    columns.push_back({"test", "Test", 160.0F, 70.0F, AE_ALIGN_START});
    m_routes.Columns(columns);
    m_routes.Cells(Guard(weak, [](RouterEditor& self, const int row, const int col) { return self.CellText(row, col); }));
    m_routes.Sortable(false);
    m_routes.OnCellClick(Guard(weak, [](RouterEditor& self, const ae::Event& event) {
        self.CellClicked(event.row, event.column, event.x, event.y);
    }));
    m_routes.OnContext(Guard(weak, [](RouterEditor& self, const ae::Event& event) { self.ShowRowMenu(event.row, event.x, event.y); }));
    m_routesHolder.Add(m_routes, ae::Slot::Fill());
    m_routes.Rows(static_cast<int>(m_document.Table().routes.size()));
}

void RouterEditor::RebuildTestStrip() {
    const std::weak_ptr<RouterEditor> weak = weak_from_this();
    m_testRows.Clear();
    // An input the table no longer has leaves the test.
    std::set<std::string> names;
    for (const RouterInput& input : m_document.Table().inputs) {
        names.insert(input.name);
    }
    std::erase_if(m_testInputs, [&](const auto& entry) { return !names.contains(entry.first); });
    for (const RouterInput& input : m_document.Table().inputs) {
        const std::string name = input.name;
        if (input.kind == RouterInputKind::Number) {
            const auto found = m_testInputs.find(name);
            ae::Widget field = ae::TextInput(found == m_testInputs.end() ? std::string{} : FormatNumber(found->second), "not set");
            field.OnChanged(Guard(weak, [name](RouterEditor& self, const ae::Event& event) {
                double value = 0.0;
                if (ParseNumber(event.text, value)) {
                    self.m_testInputs[name] = value;
                } else {
                    self.m_testInputs.erase(name);
                }
                self.m_testStale = true;
            }));
            m_testRows.Add(Row(name, field, name, kCompactPoseWorkbench ? 192.0 : 110.0));
            continue;
        }
        std::vector<std::string> items{"(not set)"};
        int selected = 0;
        const auto found = m_testInputs.find(name);
        for (std::size_t i = 0U; i < input.values.size(); ++i) {
            items.push_back(input.values[i].name);
            if (found != m_testInputs.end() && found->second == input.values[i].value) {
                selected = static_cast<int>(i) + 1;
            }
        }
        ae::Widget combo = ae::Combo(items, selected);
        combo.OnChanged(Guard(weak, [name](RouterEditor& self, const ae::Event& event) {
            const RouterInput* const found = [&]() -> const RouterInput* {
                for (const RouterInput& candidate : self.m_document.Table().inputs) {
                    if (candidate.name == name) {
                        return &candidate;
                    }
                }
                return nullptr;
            }();
            const int index = event.row - 1;
            if (found == nullptr || index < 0 || index >= static_cast<int>(found->values.size())) {
                self.m_testInputs.erase(name);
            } else {
                self.m_testInputs[name] = found->values[static_cast<std::size_t>(index)].value;
            }
            self.m_testStale = true;
        }));
        m_testRows.Add(Row(name, combo, name, kCompactPoseWorkbench ? 192.0 : 110.0));
    }
}

void RouterEditor::OpenWinningDatabase() {
    if (m_testStale) {
        RunTest();
    }
    if (!m_test.match.Found() || m_test.match.database.empty()) {
        SetStatus("The current router inputs do not select a database.", true);
        return;
    }
    const std::string wanted = m_test.match.database;
    const DocumentIo io = MakeEditorIo();
    for (const ae::ProjectFile& file : ae::ListFiles(".asset")) {
        const std::string path = ContentPath(file.path);
        const std::optional<std::string> payload = io.read ? io.read(path, kPoseDatabaseKind) : std::nullopt;
        PoseDatabaseFile database;
        if (!payload.has_value() || !ParsePoseDatabaseFile(*payload, database)) {
            continue;
        }
        const std::string id = database.databaseId.empty() ? PathToUtf8(PathFromUtf8(file.path).stem()) : database.databaseId;
        if (id == wanted) {
            if (OpenPoseSearchInWindow(path)) {
                SetStatus("Opened the router's winning database in Pose Search.");
            } else {
                SetStatus("The winning database could not be opened in Pose Search.", true);
            }
            return;
        }
    }
    SetStatus("The router selected database '" + wanted + "', but its .asset asset is not available in this project.", true);
}

void RouterEditor::RunTest() {
    LoadProjectRouters();
    const std::map<std::string, std::shared_ptr<const Router>> routers = m_projectRouters;
    m_test = m_document.Test(m_testInputs, [routers](const std::string& id) -> std::shared_ptr<const Router> {
        const auto found = routers.find(id);
        return found == routers.end() ? nullptr : found->second;
    });
    std::string text;
    if (m_test.match.Found()) {
        text = "Row \"" + m_test.match.routeId + "\" wins: searches " + m_test.match.database;
        if (m_test.match.path.size() > 1U) {
            text += "  (through " + Join(m_test.match.path, " > ") + ")";
        }
    } else {
        text = "No row holds for these inputs.";
        if (!m_test.match.problem.empty()) {
            text += " " + m_test.match.problem;
        }
    }
    m_testResult.Text(text).Color(m_test.match.Found() ? "text" : "error");
}

// ------------------------------------------------------------------------------------------------ the table

std::string RouterEditor::CellText(const int row, const int column) const {
    const Router& router = m_document.Table();
    if (row < 0 || row >= static_cast<int>(router.routes.size()) || column < 0) {
        return {};
    }
    const RouterRoute& route = router.routes[static_cast<std::size_t>(row)];
    const int inputs = static_cast<int>(router.inputs.size());
    if (column == 0) {
        return route.id;
    }
    if (column <= inputs) {
        return DescribeCell(route.cells[static_cast<std::size_t>(column - 1)]);
    }
    if (column == inputs + 1) {
        return route.router.empty() ? route.database : "router " + route.router;
    }
    if (static_cast<std::size_t>(row) >= m_test.rows.size()) {
        return {};
    }
    const RouterTestRow& test = m_test.rows[static_cast<std::size_t>(row)];
    if (m_test.match.Found() && m_test.match.route == row && m_test.match.path.size() <= 1U) {
        return "WINS";
    }
    if (test.holds) {
        return "holds";
    }
    return (test.inputMissing ? "needs " : "no: ") + test.failedInput;
}

void RouterEditor::CellClicked(const int row, const int column, const float x, const float y) {
    const int inputs = static_cast<int>(m_document.Table().inputs.size());
    if (column == 0) {
        ShowRowMenu(row, x, y);
    } else if (column >= 1 && column <= inputs) {
        ShowCellMenu(row, column - 1, x, y);
    } else if (column == inputs + 1) {
        ShowResultMenu(row, x, y);
    }
}

void RouterEditor::ShowCellMenu(const int row, const int input, const float x, const float y) {
    const Router& router = m_document.Table();
    if (row < 0 || row >= static_cast<int>(router.routes.size()) || input < 0 || input >= static_cast<int>(router.inputs.size())) {
        return;
    }
    const std::weak_ptr<RouterEditor> weak = weak_from_this();
    const RouterInput& column = router.inputs[static_cast<std::size_t>(input)];
    const auto set = [weak, row, input](RouterCell cell) {
        return Guard(weak, [row, input, cell = std::move(cell)](RouterEditor& self) {
            self.Report(self.m_document.SetCell(static_cast<std::size_t>(row), static_cast<std::size_t>(input), cell));
        });
    };
    std::vector<ae::MenuItem> items;
    items.push_back(ae::MenuItem::Item("Any", set(RouterCell{}), "", "check"));
    items.push_back(ae::MenuItem::Sep());
    if (column.kind == RouterInputKind::Number) {
        items.push_back(ae::MenuItem::Item("Within a range...", Guard(weak, [row, input](RouterEditor& self) {
                            self.RangeDialog(row, input, RouterCellOp::Range);
                        })));
        items.push_back(ae::MenuItem::Item("Outside a range...", Guard(weak, [row, input](RouterEditor& self) {
                            self.RangeDialog(row, input, RouterCellOp::Outside);
                        })));
    } else {
        std::vector<ae::MenuItem> notItems;
        for (const RouterValue& value : column.values) {
            items.push_back(ae::MenuItem::Item("is " + value.name, set(RouterCell{RouterCellOp::Is, {value.name}, 0.0, 0.0})));
            notItems.push_back(ae::MenuItem::Item(value.name, set(RouterCell{RouterCellOp::Not, {value.name}, 0.0, 0.0})));
        }
        items.push_back(ae::MenuItem::Submenu("is not", std::move(notItems)));
        items.push_back(ae::MenuItem::Sep());
        items.push_back(ae::MenuItem::Item("is one of...", Guard(weak, [row, input](RouterEditor& self) {
                            self.PickValuesDialog(row, input, RouterCellOp::OneOf);
                        })));
        items.push_back(ae::MenuItem::Item("is none of...", Guard(weak, [row, input](RouterEditor& self) {
                            self.PickValuesDialog(row, input, RouterCellOp::NoneOf);
                        })));
    }
    ae::ShowMenu(items, x, y);
}

void RouterEditor::ShowRowMenu(const int row, const float x, const float y) {
    const Router& router = m_document.Table();
    if (row < 0 || row >= static_cast<int>(router.routes.size())) {
        return;
    }
    const std::weak_ptr<RouterEditor> weak = weak_from_this();
    const std::size_t index = static_cast<std::size_t>(row);
    const std::size_t last = router.routes.size() - 1U;
    std::vector<ae::MenuItem> items;
    items.push_back(ae::MenuItem::Item("Rename...", Guard(weak, [index](RouterEditor& self) {
                        const auto& routes = self.m_document.Table().routes;
                        if (index >= routes.size()) {
                            return;
                        }
                        self.AskText("Rename row", "Name", routes[index].id, "Rename", [weak = self.weak_from_this(), index](const std::string& name) {
                            if (const auto editor = weak.lock()) {
                                editor->Report(editor->m_document.RenameRoute(index, name));
                            }
                        });
                    }), "", "settings"));
    items.push_back(ae::MenuItem::Item("Add a row below", Guard(weak, [row](RouterEditor& self) {
                        const auto databases = self.ProjectDatabases();
                        const auto& routes = self.m_document.Table().routes;
                        std::string database = routes[static_cast<std::size_t>(row)].database;
                        std::string nested = routes[static_cast<std::size_t>(row)].router;
                        if (database.empty() && nested.empty() && !databases.empty()) {
                            database = databases.front();
                        }
                        self.Report(self.m_document.AddRoute(row, database, nested));
                    }), "", "plus"));
    items.push_back(ae::MenuItem::Item("Duplicate", Guard(weak, [index](RouterEditor& self) { self.Report(self.m_document.DuplicateRoute(index)); }), "", "duplicate"));
    items.push_back(ae::MenuItem::Sep());
    ae::MenuItem up = ae::MenuItem::Item("Move up", Guard(weak, [index](RouterEditor& self) { self.Report(self.m_document.MoveRoute(index, index - 1U)); }));
    up.enabled = index > 0U;
    ae::MenuItem down = ae::MenuItem::Item("Move down", Guard(weak, [index](RouterEditor& self) { self.Report(self.m_document.MoveRoute(index, index + 1U)); }));
    down.enabled = index < last;
    items.push_back(std::move(up));
    items.push_back(std::move(down));
    items.push_back(ae::MenuItem::Sep());
    items.push_back(ae::MenuItem::Item("Remove", Guard(weak, [index](RouterEditor& self) { self.Report(self.m_document.RemoveRoute(index)); }), "", "trash"));
    ae::ShowMenu(items, x, y);
}

void RouterEditor::ShowResultMenu(const int row, const float x, const float y) {
    if (row < 0 || row >= static_cast<int>(m_document.Table().routes.size())) {
        return;
    }
    const std::weak_ptr<RouterEditor> weak = weak_from_this();
    const std::size_t index = static_cast<std::size_t>(row);
    std::vector<ae::MenuItem> items;
    for (const std::string& database : ProjectDatabases()) {
        items.push_back(ae::MenuItem::Item(database, Guard(weak, [index, database](RouterEditor& self) {
                            self.Report(self.m_document.SetResult(index, database, {}));
                        }), "", "pose_database"));
    }
    if (items.empty()) {
        items.push_back(ae::MenuItem::Item("No Pose Database in the project.", {}).Disabled());
    }
    std::vector<ae::MenuItem> routers;
    for (const std::string& router : ProjectRouters()) {
        if (router != m_document.Table().id) {
            routers.push_back(ae::MenuItem::Item(router, Guard(weak, [index, router](RouterEditor& self) {
                                  self.Report(self.m_document.SetResult(index, {}, router));
                              }), "", "pose_router"));
        }
    }
    items.push_back(ae::MenuItem::Sep());
    if (routers.empty()) {
        items.push_back(ae::MenuItem::Item("Another router (none in the project)", {}).Disabled());
    } else {
        items.push_back(ae::MenuItem::Submenu("Another router", std::move(routers)));
    }
    items.push_back(ae::MenuItem::Item("A name that is not in the project yet...", Guard(weak, [index](RouterEditor& self) {
                        self.AskText("Pose Database", "Database id", {}, "Use", [weak = self.weak_from_this(), index](const std::string& name) {
                            if (const auto editor = weak.lock()) {
                                editor->Report(editor->m_document.SetResult(index, name, {}));
                            }
                        });
                    })));
    ae::ShowMenu(items, x, y);
}

void RouterEditor::ShowInputMenu(const int input, const float x, const float y) {
    const Router& router = m_document.Table();
    if (input < 0 || input >= static_cast<int>(router.inputs.size())) {
        return;
    }
    const std::weak_ptr<RouterEditor> weak = weak_from_this();
    const std::size_t index = static_cast<std::size_t>(input);
    const RouterInput& column = router.inputs[index];
    std::vector<ae::MenuItem> items;
    items.push_back(ae::MenuItem::Item("Rename...", Guard(weak, [index](RouterEditor& self) {
                        const auto& inputs = self.m_document.Table().inputs;
                        if (index >= inputs.size()) {
                            return;
                        }
                        self.AskText("Rename input", "Name", inputs[index].name, "Rename", [weak = self.weak_from_this(), index](const std::string& name) {
                            if (const auto editor = weak.lock()) {
                                editor->Report(editor->m_document.RenameInput(index, name));
                            }
                        });
                    }), "", "settings"));
    if (column.kind == RouterInputKind::Enum) {
        items.push_back(ae::MenuItem::Item("Add a value...", Guard(weak, [input](RouterEditor& self) { self.AddValueDialog(input); }), "", "plus"));
        std::vector<ae::MenuItem> rename;
        std::vector<ae::MenuItem> remove;
        for (const RouterValue& value : column.values) {
            const std::string name = value.name;
            rename.push_back(ae::MenuItem::Item(name, Guard(weak, [index, name](RouterEditor& self) {
                                 self.AskText("Rename value", "Name", name, "Rename", [weak = self.weak_from_this(), index, name](const std::string& to) {
                                     if (const auto editor = weak.lock()) {
                                         editor->Report(editor->m_document.RenameValue(index, name, to));
                                     }
                                 });
                             })));
            remove.push_back(ae::MenuItem::Item(name, Guard(weak, [index, name](RouterEditor& self) {
                                 self.Report(self.m_document.RemoveValue(index, name));
                             })));
        }
        items.push_back(ae::MenuItem::Submenu("Rename a value", std::move(rename)));
        items.push_back(ae::MenuItem::Submenu("Remove a value", std::move(remove)));
    }
    items.push_back(ae::MenuItem::Sep());
    items.push_back(ae::MenuItem::Item("Remove input", Guard(weak, [index](RouterEditor& self) { self.Report(self.m_document.RemoveInput(index)); }), "", "trash"));
    ae::ShowMenu(items, x, y);
}

// ------------------------------------------------------------------------------------------------ dialogs

void RouterEditor::AskText(const std::string& title, const std::string& label, const std::string& initial, const std::string& accept,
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

void RouterEditor::PickValuesDialog(const int row, const int input, const RouterCellOp op) {
    const Router& router = m_document.Table();
    if (row < 0 || row >= static_cast<int>(router.routes.size()) || input < 0 || input >= static_cast<int>(router.inputs.size())) {
        return;
    }
    const RouterCell& current = router.routes[static_cast<std::size_t>(row)].cells[static_cast<std::size_t>(input)];
    ae::Widget form = ae::VBox(4.0);
    form.Padding(8.0);
    std::vector<std::pair<std::string, ae::Widget>> boxes;
    for (const RouterValue& value : router.inputs[static_cast<std::size_t>(input)].values) {
        const bool on = std::ranges::find(current.names, value.name) != current.names.end();
        ae::Widget box = ae::CheckBox(value.name, on);
        form.Add(box);
        boxes.emplace_back(value.name, box);
    }
    const std::weak_ptr<RouterEditor> weak = weak_from_this();
    ae::ShowDialog(op == RouterCellOp::OneOf ? "Is one of" : "Is none of", form,
                   {{"Cancel", false, {}},
                    {"Apply", true, Guard(weak, [row, input, op, boxes](RouterEditor& self) {
                         RouterCell cell;
                         cell.op = op;
                         for (const auto& [name, box] : boxes) {
                             if (box.IsChecked()) {
                                 cell.names.push_back(name);
                             }
                         }
                         if (cell.names.empty()) {
                             self.SetStatus("Pick at least one value.", true);
                             return;
                         }
                         self.Report(self.m_document.SetCell(static_cast<std::size_t>(row), static_cast<std::size_t>(input), cell));
                     })}},
                   320.0F);
}

void RouterEditor::RangeDialog(const int row, const int input, const RouterCellOp op) {
    const Router& router = m_document.Table();
    if (row < 0 || row >= static_cast<int>(router.routes.size()) || input < 0 || input >= static_cast<int>(router.inputs.size())) {
        return;
    }
    const RouterCell& current = router.routes[static_cast<std::size_t>(row)].cells[static_cast<std::size_t>(input)];
    const bool had = current.op == RouterCellOp::Range || current.op == RouterCellOp::Outside;
    const ae::Widget low = ae::TextInput(had ? FormatNumber(current.min) : "0", "From");
    const ae::Widget high = ae::TextInput(had ? FormatNumber(current.max) : "1", "To");
    ae::Widget form = ae::VBox(6.0);
    form.Padding(8.0);
    form.Add(Row("From", low, "The lowest value of the range, included"));
    form.Add(Row("To", high, "The highest value of the range, included"));
    const std::weak_ptr<RouterEditor> weak = weak_from_this();
    ae::ShowDialog(op == RouterCellOp::Range ? "Within a range" : "Outside a range", form,
                   {{"Cancel", false, {}},
                    {"Apply", true, Guard(weak, [row, input, op, low, high](RouterEditor& self) {
                         RouterCell cell;
                         cell.op = op;
                         if (!ParseNumber(low.GetText(), cell.min) || !ParseNumber(high.GetText(), cell.max)) {
                             self.SetStatus("The range needs two numbers.", true);
                             return;
                         }
                         self.Report(self.m_document.SetCell(static_cast<std::size_t>(row), static_cast<std::size_t>(input), cell));
                     })}},
                   340.0F);
}

void RouterEditor::AddInputDialog() {
    const ae::Widget name = ae::TextInput("", "Name of the graph's number parameter");
    const ae::Widget kind = ae::Segmented({"Enum", "Number", "Flag"}, 0);
    ae::Widget form = ae::VBox(6.0);
    form.Padding(8.0);
    form.Add(Row("Name", name, "The graph gives this input as a number parameter of this name"));
    form.Add(Row("Kind", kind, "Enum: named values. Number: a range. Flag: off or on"));
    const std::weak_ptr<RouterEditor> weak = weak_from_this();
    ae::ShowDialog("Add Input", form,
                   {{"Cancel", false, {}},
                    {"Add", true, Guard(weak, [name, kind](RouterEditor& self) {
                         constexpr RouterInputKind kinds[] = {RouterInputKind::Enum, RouterInputKind::Number, RouterInputKind::Flag};
                         const int picked = std::clamp(kind.SelectedIndex(), 0, 2);
                         self.Report(self.m_document.AddInput(Trim(name.GetText()), kinds[picked]));
                     })}},
                   400.0F);
}

void RouterEditor::AddValueDialog(const int input) {
    const Router& router = m_document.Table();
    if (input < 0 || input >= static_cast<int>(router.inputs.size())) {
        return;
    }
    double next = 0.0;
    for (const RouterValue& value : router.inputs[static_cast<std::size_t>(input)].values) {
        next = std::max(next, std::floor(value.value) + 1.0);
    }
    const ae::Widget name = ae::TextInput("", "Name of the value");
    const ae::Widget number = ae::TextInput(FormatNumber(next), "The number the graph gives for it");
    ae::Widget form = ae::VBox(6.0);
    form.Padding(8.0);
    form.Add(Row("Name", name));
    form.Add(Row("Number", number, "The graph's parameter holds this number while the character is in this state"));
    const std::weak_ptr<RouterEditor> weak = weak_from_this();
    ae::ShowDialog("Add Value", form,
                   {{"Cancel", false, {}},
                    {"Add", true, Guard(weak, [input, name, number](RouterEditor& self) {
                         double value = 0.0;
                         if (!ParseNumber(number.GetText(), value)) {
                             self.SetStatus("The number is not a number.", true);
                             return;
                         }
                         self.Report(self.m_document.AddValue(static_cast<std::size_t>(input), Trim(name.GetText()), value));
                     })}},
                   400.0F);
}

void RouterEditor::FillDialog() {
    const Router& router = m_document.Table();
    std::vector<std::pair<std::size_t, ae::Widget>> boxes;
    ae::Widget form = ae::VBox(6.0);
    form.Padding(8.0);
    form.Add(Dim("Adds a row for every combination of the inputs you tick. Combinations that already have a row are skipped."));
    for (std::size_t i = 0U; i < router.inputs.size(); ++i) {
        if (router.inputs[i].kind == RouterInputKind::Number) {
            continue;
        }
        ae::Widget box = ae::CheckBox(router.inputs[i].name + "  (" + std::to_string(router.inputs[i].values.size()) + " values)", true);
        form.Add(box);
        boxes.emplace_back(i, box);
    }
    if (boxes.empty()) {
        form.Add(Dim("There is no enum or flag input to fill from."));
    }
    const ae::Widget naming = ae::TextInput("", "{stance}_{gait}, or empty to join the values");
    form.Add(Row("Row names", naming, "{input} stands for the value chosen for that input"));
    std::vector<std::string> targets;
    std::vector<bool> isRouter;
    for (const std::string& database : ProjectDatabases()) {
        targets.push_back(database);
        isRouter.push_back(false);
    }
    for (const std::string& other : ProjectRouters()) {
        if (other != router.id) {
            targets.push_back("router " + other);
            isRouter.push_back(true);
        }
    }
    const ae::Widget target = ae::Combo(targets.empty() ? std::vector<std::string>{"(none in the project)"} : targets);
    const ae::Widget typed = ae::TextInput("", "or type a database id");
    form.Add(Row("Searches", target, "What every new row searches; change single rows afterwards"));
    form.Add(Row("", typed, "A database that is not in the project yet"));
    const std::weak_ptr<RouterEditor> weak = weak_from_this();
    ae::ShowDialog("Fill rows", form,
                   {{"Cancel", false, {}},
                    {"Add rows", true, Guard(weak, [boxes, naming, target, typed, targets, isRouter](RouterEditor& self) {
                         std::vector<std::size_t> chosen;
                         for (const auto& [input, box] : boxes) {
                             if (box.IsChecked()) {
                                 chosen.push_back(input);
                             }
                         }
                         std::string database;
                         std::string nested;
                         if (const std::string name = Trim(typed.GetText()); !name.empty()) {
                             database = name;
                         } else if (const int pick = target.SelectedIndex(); pick >= 0 && pick < static_cast<int>(targets.size())) {
                             if (isRouter[static_cast<std::size_t>(pick)]) {
                                 nested = targets[static_cast<std::size_t>(pick)].substr(7U);
                             } else {
                                 database = targets[static_cast<std::size_t>(pick)];
                             }
                         }
                         std::size_t added = 0U;
                         const std::string refusal =
                             self.m_document.BulkFill(chosen, Trim(naming.GetText()), database, nested, kFillRowLimit, &added);
                         self.Report(refusal);
                         if (refusal.empty()) {
                             self.SetStatus(added == 0U ? "Every combination already has a row." : "Added " + std::to_string(added) + " rows.");
                         }
                     })}},
                   460.0F);
}

// ------------------------------------------------------------------------------------------------ the project

std::vector<std::string> RouterEditor::ProjectDatabases() const {
    std::vector<std::string> ids;
    const DocumentIo io = MakeEditorIo();
    for (const ae::ProjectFile& file : ae::ListFiles(".asset")) {
        const std::optional<std::string> payload = io.read(ContentPath(file.path), kPoseDatabaseKind);
        PoseDatabaseFile parsed;
        std::string id = payload.has_value() && ParsePoseDatabaseFile(*payload, parsed) ? parsed.databaseId : std::string{};
        if (id.empty()) {
            id = PathToUtf8(PathFromUtf8(file.path).stem());
        }
        if (std::ranges::find(ids, id) == ids.end()) {
            ids.push_back(std::move(id));
        }
    }
    std::ranges::sort(ids);
    return ids;
}

std::vector<std::string> RouterEditor::ProjectRouters() const {
    std::vector<std::string> ids;
    for (const auto& [id, router] : m_projectRouters) {
        ids.push_back(id);
    }
    return ids;
}

void RouterEditor::LoadProjectRouters() {
    m_projectRouters.clear();
    const DocumentIo io = MakeEditorIo();
    for (const ae::ProjectFile& file : ae::ListFiles(".asset")) {
        const std::optional<std::string> payload = io.read(ContentPath(file.path), kPoseRouterKind);
        Router router;
        if (payload.has_value() && ParseRouter(*payload, router).IsValid()) {
            const std::string id = router.id;
            m_projectRouters[id] = std::make_shared<const Router>(std::move(router));
        }
    }
}

// ------------------------------------------------------------------------------------------------ saving and closing

void RouterEditor::Save() {
    const DocumentResult result = m_document.Save();
    Changed();
    SetStatus(result.IsOk() ? "Saved." : result.message, !result.IsOk());
}

void RouterEditor::RequestClose(std::function<void()> onClosed) {
    if (m_closeAsked) {
        return;
    }
    if (!m_document.IsDirty()) {
        onClosed();
        return;
    }
    m_closeAsked = true;
    m_onClosed = std::move(onClosed);
    const std::weak_ptr<RouterEditor> weak = weak_from_this();
    ae::Widget content = ae::Label("This router has unsaved changes.");
    content.Padding(8.0);
    std::vector<ae::DialogButton> buttons;
    buttons.push_back({"Cancel", false, Guard(weak, [](RouterEditor& self) { self.m_closeAsked = false; })});
    buttons.push_back({"Don't Save", false, Guard(weak, [](RouterEditor& self) {
                           self.m_closeAsked = false;
                           if (self.m_onClosed) {
                               self.m_onClosed();
                           }
                       })});
    buttons.push_back({"Save", true, Guard(weak, [](RouterEditor& self) {
                           self.m_closeAsked = false;
                           self.Save();
                           if (!self.m_document.IsDirty() && self.m_onClosed) {
                               self.m_onClosed();
                           }
                       })});
    ae::ShowDialog("Close Pose Router", content, std::move(buttons), 420.0F);
}

} // namespace AE::PoseDrive
