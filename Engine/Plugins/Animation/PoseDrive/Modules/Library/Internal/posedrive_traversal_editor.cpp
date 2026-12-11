// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "posedrive_traversal_editor.h"

#include "posedrive_compact_workbench.h"
#include "posedrive_editor_io.h"
#include "posedrive_environment.h"
#include "posedrive_graph_node.h"
#include "posedrive_obstacle_shape.h"
#include "posedrive_runtime_databases.h"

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
[[nodiscard]] auto Guard(const std::weak_ptr<TraversalEditor>& weak, F fn) {
    return [weak, fn = std::move(fn)](auto&&... args) {
        using Result = std::invoke_result_t<const F&, TraversalEditor&, decltype(args)&...>;
        if (const std::shared_ptr<TraversalEditor> self = weak.lock()) {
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

/// "obstacle.height 0.5 .. 1.4", "gap.width up to 2", "env.slope from 10".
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

[[nodiscard]] std::string NumberKind(const std::string& name) {
    if (IsShapeName(name)) {
        return "shape probe";
    }
    if (IsEnvironmentName(name)) {
        return "environment probe";
    }
    return "graph parameter";
}

} // namespace

TraversalEditor::TraversalEditor(std::string path) : m_path(std::move(path)), m_document(MakeEditorIo()) {}

TraversalEditor::~TraversalEditor() = default;

bool TraversalEditor::Start() {
    const DocumentResult result = m_document.Open(PathFromUtf8(m_path));
    if (!result.IsOk()) {
        m_error = result.message;
        return false;
    }
    m_databases = ProjectDatabases();
    return true;
}

// ------------------------------------------------------------------------------------------------ widgets

ae::Widget TraversalEditor::Toolbar() {
    return BuildToolbar();
}

ae::Widget TraversalEditor::Body(const bool toolbar) {
    ae::Widget window = ae::VBox();
    if (toolbar) {
        ae::Widget bar = ae::Panel();
        bar.Add(BuildToolbar());
        window.Add(bar);
    }
    if constexpr (kCompactPoseWorkbench) {
        window.Add(CompactPoseWorkbench({
            {"Rules", BuildRulesPane()},
            {"Numbers", BuildNumbersPane()},
            {"Test", CompactPoseForm(BuildTestPane())},
            {"Problems", BuildProblemsPane()},
        }), ae::Slot::Fill());
    } else {
        ae::Widget top = ae::SplitH();
        top.Add(ae::Panel().Add(BuildRulesPane()), ae::Slot::Pane(0.0F, 420.0F).Stretch(1.0F));
        top.Add(ae::Panel().Add(BuildNumbersPane()), ae::Slot::Pane(340.0F, 240.0F));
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

ae::Widget TraversalEditor::BuildToolbar() {
    const std::weak_ptr<TraversalEditor> weak = weak_from_this();
    ae::Widget row = ae::HBox(4.0);
    row.Padding(4.0);
    m_saveButton = ae::ToolButton("save", "Save the traversal rules", "Save");
    m_saveButton.OnClick(Guard(weak, [](TraversalEditor& self) { self.Save(); }));
    row.Add(m_saveButton, Centre());
    m_undoButton = ae::ToolButton("undo", "Undo the last edit");
    m_undoButton.OnClick(Guard(weak, [](TraversalEditor& self) {
        if (self.m_document.Undo()) {
            self.Changed();
        }
    }));
    row.Add(m_undoButton, Centre());
    m_redoButton = ae::ToolButton("redo", "Redo");
    m_redoButton.OnClick(Guard(weak, [](TraversalEditor& self) {
        if (self.m_document.Redo()) {
            self.Changed();
        }
    }));
    row.Add(m_redoButton, Centre());
    return row;
}

ae::Widget TraversalEditor::BuildRulesPane() {
    const std::weak_ptr<TraversalEditor> weak = weak_from_this();
    ae::Widget column = ae::VBox(4.0);
    column.Padding(8.0);
    ae::Widget header = ae::HBox(4.0);
    header.Add(Heading("Rules"), ae::Slot::Aligned(AE_ALIGN_FILL, AE_ALIGN_CENTER).Stretch(1.0F));
    ae::Widget add = ae::ToolButton("plus", "Add a rule at the end", "Rule");
    add.OnClick(Guard(weak, [](TraversalEditor& self) {
        self.AddRuleDialog(static_cast<int>(self.m_document.Rules().rules.size()) - 1);
    }));
    header.Add(add, Centre());
    column.Add(header);
    column.Add(Dim("A rule fits when all its conditions hold. Several can fit; the search ranks them. Click a cell to edit it."));
    m_rules.Columns({{"rule", "Rule", 120.0F, 60.0F, AE_ALIGN_START},
                     {"when", "Fits when", 300.0F, 100.0F, AE_ALIGN_START},
                     {"tags", "Poses tagged", 160.0F, 70.0F, AE_ALIGN_START},
                     {"test", "Test", 200.0F, 70.0F, AE_ALIGN_START}});
    m_rules.Cells(Guard(weak, [](TraversalEditor& self, const int row, const int col) { return self.CellText(row, col); }));
    m_rules.Sortable(false);
    m_rules.OnCellClick(Guard(weak, [](TraversalEditor& self, const ae::Event& event) {
        self.CellClicked(event.row, event.column, event.x, event.y);
    }));
    m_rules.OnContext(Guard(weak, [](TraversalEditor& self, const ae::Event& event) { self.ShowRuleMenu(event.row, event.x, event.y); }));
    column.Add(m_rules, ae::Slot::Fill());
    return column;
}

ae::Widget TraversalEditor::BuildNumbersPane() {
    const std::weak_ptr<TraversalEditor> weak = weak_from_this();
    ae::Widget column = ae::VBox(4.0);
    column.Padding(8.0);
    column.Add(Heading("Numbers"));
    column.Add(Dim("What the rules read. Shape and environment numbers come from the probes; others from graph parameters."));
    m_numbers.Columns({{"name", "Number", 150.0F, 80.0F, AE_ALIGN_START},
                       {"kind", "From", 110.0F, 60.0F, AE_ALIGN_START},
                       {"rules", "Rules", 50.0F, 40.0F, AE_ALIGN_END}});
    m_numbers.Cells(Guard(weak, [](TraversalEditor& self, const int row, const int col) -> std::string {
        const std::vector<std::string> names = self.NumbersRead();
        if (row < 0 || row >= static_cast<int>(names.size())) {
            return {};
        }
        const std::string& name = names[static_cast<std::size_t>(row)];
        if (col == 0) {
            return name;
        }
        if (col == 1) {
            return NumberKind(name);
        }
        int count = 0;
        for (const TraversalRule& rule : self.m_document.Rules().rules) {
            for (const TraversalCondition& condition : rule.conditions) {
                if (condition.name == name) {
                    ++count;
                    break;
                }
            }
        }
        return std::to_string(count);
    }));
    m_numbers.Sortable(false);
    column.Add(m_numbers, ae::Slot::Fill());
    return column;
}

ae::Widget TraversalEditor::BuildTestPane() {
    ae::Widget column = ae::VBox(6.0);
    column.Padding(8.0);
    column.Add(Heading("Test"));
    column.Add(Dim("Give the numbers a value to see which rules fit. The Test column says why the others do not."));
    m_testRows = ae::VBox(4.0);
    column.Add(m_testRows);
    m_testResult = ae::Label("");
    m_testResult.Font("semibold");
    column.Add(m_testResult);
    return column;
}

ae::Widget TraversalEditor::BuildProblemsPane() {
    const std::weak_ptr<TraversalEditor> weak = weak_from_this();
    ae::Widget column = ae::VBox(4.0);
    column.Padding(8.0);
    column.Add(Heading("Problems"));
    std::vector<std::string> items{"(rules alone)"};
    for (const std::string& database : m_databases) {
        items.push_back(database);
    }
    m_databaseCombo = ae::Combo(items, 0);
    m_databaseCombo.OnChanged(Guard(weak, [](TraversalEditor& self, const ae::Event& event) {
        const int index = event.row - 1;
        self.m_checkAgainst =
            index >= 0 && index < static_cast<int>(self.m_databases.size()) ? self.m_databases[static_cast<std::size_t>(index)] : std::string{};
        self.Changed();
    }));
    column.Add(Row("Check against", m_databaseCombo, "A Pose Database to check the tags and the clips against"));
    m_problemSummary = Dim("");
    column.Add(m_problemSummary);
    m_problems.Columns({{"problem", "What", 640.0F, 120.0F, AE_ALIGN_START}});
    m_problems.Cells(Guard(weak, [](TraversalEditor& self, const int row, const int) -> std::string {
        if (row < 0 || row >= static_cast<int>(self.m_problemList.size())) {
            return {};
        }
        return self.m_problemList[static_cast<std::size_t>(row)].text;
    }));
    m_problems.Sortable(false);
    column.Add(m_problems, ae::Slot::Fill());
    return column;
}

std::vector<ae::MenuItem> TraversalEditor::Menus() {
    const std::weak_ptr<TraversalEditor> weak = weak_from_this();
    std::vector<ae::MenuItem> menus;
    menus.push_back(ae::MenuItem::Submenu(
        "File", {ae::MenuItem::Item("Save", Guard(weak, [](TraversalEditor& self) { self.Save(); }), "Ctrl+S", "save")}));
    menus.push_back(ae::MenuItem::Submenu(
        "Edit", {ae::MenuItem::Item("Undo", Guard(weak, [](TraversalEditor& self) {
                     if (self.m_document.Undo()) {
                         self.Changed();
                     }
                 }), "Ctrl+Z", "undo"),
                 ae::MenuItem::Item("Redo", Guard(weak, [](TraversalEditor& self) {
                     if (self.m_document.Redo()) {
                         self.Changed();
                     }
                 }), "Ctrl+Y", "redo"),
                 ae::MenuItem::Sep(),
                 ae::MenuItem::Item("Add a rule...", Guard(weak, [](TraversalEditor& self) {
                     self.AddRuleDialog(static_cast<int>(self.m_document.Rules().rules.size()) - 1);
                 }), "", "plus")}));
    menus.push_back(ae::MenuItem::Submenu(
        "Help", {ae::MenuItem::Item("Traversal rules say when a way past an obstacle is possible.", {}).Disabled(),
                 ae::MenuItem::Item("A rule fits when all its conditions hold; the pose tags say which clips serve it.", {}).Disabled()}));
    return menus;
}

// ------------------------------------------------------------------------------------------------ frame

void TraversalEditor::Frame() {
    Refresh();
    if (m_document.IsDirty() != m_shownDirty) {
        m_shownDirty = m_document.IsDirty();
        if (m_onDirty) {
            m_onDirty(m_shownDirty);
        }
    }
}

void TraversalEditor::SetStatus(const std::string& text, const bool problem) {
    if (m_status) {
        m_status.Text(text).Color(problem ? "error" : "dim");
    }
}

void TraversalEditor::Report(const std::string& refusal) {
    if (refusal.empty()) {
        Changed();
        SetStatus({});
    } else {
        SetStatus(refusal, true);
    }
}

std::vector<std::string> TraversalEditor::NumbersRead() const {
    std::vector<std::string> names;
    for (const TraversalRule& rule : m_document.Rules().rules) {
        for (const TraversalCondition& condition : rule.conditions) {
            if (std::ranges::find(names, condition.name) == names.end()) {
                names.push_back(condition.name);
            }
        }
    }
    return names;
}

void TraversalEditor::Refresh() {
    m_saveButton.Enabled(m_document.IsDirty());
    m_undoButton.Enabled(m_document.CanUndo());
    m_redoButton.Enabled(m_document.CanRedo());
    if (m_shownRevision == m_revision && !m_testStale) {
        return;
    }
    if (m_shownRevision != m_revision) {
        m_shownRevision = m_revision;
        const std::string structure = Join(NumbersRead(), ";");
        if (structure != m_structure || m_structure.empty()) {
            m_structure = structure;
            RebuildTestStrip();
        }
        const std::shared_ptr<const LibraryEntry> entry = CheckedEntry();
        m_problemList = m_document.Problems(entry.get());
        m_problems.Rows(static_cast<int>(m_problemList.size())).Refresh();
        std::string summary = m_problemList.empty() ? "No problems." : std::to_string(m_problemList.size()) + " to look at.";
        if (!m_checkAgainst.empty() && !entry) {
            summary += " The database " + m_checkAgainst + " is not built, so only the rules were checked.";
        }
        m_problemSummary.Text(summary);
        m_numbers.Rows(static_cast<int>(NumbersRead().size())).Refresh();
    }
    m_testStale = false;
    RunTest();
    m_rules.Rows(static_cast<int>(m_document.Rules().rules.size())).Refresh();
}

void TraversalEditor::RebuildTestStrip() {
    const std::weak_ptr<TraversalEditor> weak = weak_from_this();
    m_testRows.Clear();
    const std::vector<std::string> names = NumbersRead();
    std::erase_if(m_testNumbers, [&](const auto& entry) { return std::ranges::find(names, entry.first) == names.end(); });
    for (const std::string& name : names) {
        const auto found = m_testNumbers.find(name);
        ae::Widget field = ae::TextInput(found == m_testNumbers.end() ? std::string{} : FormatNumber(found->second), "not set");
        field.OnChanged(Guard(weak, [name](TraversalEditor& self, const ae::Event& event) {
            double value = 0.0;
            if (ParseNumber(event.text, value)) {
                self.m_testNumbers[name] = value;
            } else {
                self.m_testNumbers.erase(name);
            }
            self.m_testStale = true;
        }));
        m_testRows.Add(Row(name, field, name, kCompactPoseWorkbench ? 192.0 : 110.0));
    }
}

void TraversalEditor::RunTest() {
    const std::map<std::string, double> numbers = m_testNumbers;
    m_test = m_document.Test([numbers](const std::string& name, double& out) {
        const auto found = numbers.find(name);
        if (found == numbers.end()) {
            return false;
        }
        out = found->second;
        return true;
    });
    std::string text;
    if (m_test.ranked.empty()) {
        text = "No rule fits these numbers.";
    } else {
        text = "Fits: ";
        for (std::size_t i = 0U; i < m_test.ranked.size(); ++i) {
            text += (i == 0U ? "" : ", ") + m_test.ranked[i].id;
        }
        text += ". Most comfortable: " + m_test.ranked.front().id + ".";
    }
    m_testResult.Text(text).Color(m_test.ranked.empty() ? "error" : "text");
}

// ------------------------------------------------------------------------------------------------ the table

std::string TraversalEditor::CellText(const int row, const int column) const {
    const auto& rules = m_document.Rules().rules;
    if (row < 0 || row >= static_cast<int>(rules.size())) {
        return {};
    }
    const TraversalRule& rule = rules[static_cast<std::size_t>(row)];
    if (column == 0) {
        return rule.id;
    }
    if (column == 1) {
        std::string text;
        for (const TraversalCondition& condition : rule.conditions) {
            text += (text.empty() ? "" : "  and  ") + DescribeCondition(condition);
        }
        return text;
    }
    if (column == 2) {
        return Join(rule.tags, ", ");
    }
    if (static_cast<std::size_t>(row) >= m_test.rows.size()) {
        return {};
    }
    const TraversalTestRow& test = m_test.rows[static_cast<std::size_t>(row)];
    if (!m_test.ranked.empty() && m_test.ranked.front().rule == static_cast<std::size_t>(row)) {
        return "BEST (margin " + FormatNumber(test.margin) + ")";
    }
    return test.fits ? "fits (margin " + FormatNumber(test.margin) + ")" : test.reason;
}

void TraversalEditor::CellClicked(const int row, const int column, const float x, const float y) {
    if (column == 0) {
        ShowRuleMenu(row, x, y);
    } else if (column == 1) {
        ShowConditionsMenu(row, x, y);
    } else if (column == 2) {
        ShowTagsMenu(row, x, y);
    }
}

void TraversalEditor::ShowRuleMenu(const int row, const float x, const float y) {
    const auto& rules = m_document.Rules().rules;
    if (row < 0 || row >= static_cast<int>(rules.size())) {
        return;
    }
    const std::weak_ptr<TraversalEditor> weak = weak_from_this();
    const std::size_t index = static_cast<std::size_t>(row);
    const std::size_t last = rules.size() - 1U;
    std::vector<ae::MenuItem> items;
    items.push_back(ae::MenuItem::Item("Rename...", Guard(weak, [index](TraversalEditor& self) {
                        const auto& all = self.m_document.Rules().rules;
                        if (index >= all.size()) {
                            return;
                        }
                        self.AskText("Rename rule", "Name", all[index].id, "Rename", [weak = self.weak_from_this(), index](const std::string& name) {
                            if (const auto editor = weak.lock()) {
                                editor->Report(editor->m_document.RenameRule(index, name));
                            }
                        });
                    }), "", "settings"));
    items.push_back(ae::MenuItem::Item("Add a rule below...", Guard(weak, [row](TraversalEditor& self) { self.AddRuleDialog(row); }), "", "plus"));
    items.push_back(ae::MenuItem::Item("Duplicate", Guard(weak, [index](TraversalEditor& self) { self.Report(self.m_document.DuplicateRule(index)); }), "", "duplicate"));
    items.push_back(ae::MenuItem::Sep());
    ae::MenuItem up = ae::MenuItem::Item("Move up", Guard(weak, [index](TraversalEditor& self) { self.Report(self.m_document.MoveRule(index, index - 1U)); }));
    up.enabled = index > 0U;
    ae::MenuItem down = ae::MenuItem::Item("Move down", Guard(weak, [index](TraversalEditor& self) { self.Report(self.m_document.MoveRule(index, index + 1U)); }));
    down.enabled = index < last;
    items.push_back(std::move(up));
    items.push_back(std::move(down));
    items.push_back(ae::MenuItem::Sep());
    items.push_back(ae::MenuItem::Item("Remove", Guard(weak, [index](TraversalEditor& self) { self.Report(self.m_document.RemoveRule(index)); }), "", "trash"));
    ae::ShowMenu(items, x, y);
}

void TraversalEditor::ShowConditionsMenu(const int row, const float x, const float y) {
    const auto& rules = m_document.Rules().rules;
    if (row < 0 || row >= static_cast<int>(rules.size())) {
        return;
    }
    const std::weak_ptr<TraversalEditor> weak = weak_from_this();
    const std::size_t index = static_cast<std::size_t>(row);
    const TraversalRule& rule = rules[index];
    std::vector<ae::MenuItem> items;
    items.push_back(ae::MenuItem::Item("Add a condition...", Guard(weak, [row](TraversalEditor& self) { self.ConditionDialog(row, -1); }), "", "plus"));
    std::vector<ae::MenuItem> edit;
    std::vector<ae::MenuItem> remove;
    for (std::size_t i = 0U; i < rule.conditions.size(); ++i) {
        const std::string text = DescribeCondition(rule.conditions[i]);
        const int condition = static_cast<int>(i);
        edit.push_back(ae::MenuItem::Item(text, Guard(weak, [row, condition](TraversalEditor& self) { self.ConditionDialog(row, condition); })));
        remove.push_back(ae::MenuItem::Item(text, Guard(weak, [index, i](TraversalEditor& self) {
                             self.Report(self.m_document.RemoveCondition(index, i));
                         })));
    }
    items.push_back(ae::MenuItem::Submenu("Edit a condition", std::move(edit)));
    items.push_back(ae::MenuItem::Submenu("Remove a condition", std::move(remove)));
    ae::ShowMenu(items, x, y);
}

void TraversalEditor::ShowTagsMenu(const int row, const float x, const float y) {
    const auto& rules = m_document.Rules().rules;
    if (row < 0 || row >= static_cast<int>(rules.size())) {
        return;
    }
    const std::weak_ptr<TraversalEditor> weak = weak_from_this();
    const std::size_t index = static_cast<std::size_t>(row);
    std::vector<ae::MenuItem> items;
    items.push_back(ae::MenuItem::Item("Add a tag...", Guard(weak, [row](TraversalEditor& self) { self.AddTagDialog(row); }), "", "plus"));
    std::vector<ae::MenuItem> remove;
    std::vector<ae::MenuItem> rename;
    for (const std::string& tag : rules[index].tags) {
        remove.push_back(ae::MenuItem::Item(tag, Guard(weak, [index, tag](TraversalEditor& self) {
                             self.Report(self.m_document.RemoveTag(index, tag));
                         })));
        rename.push_back(ae::MenuItem::Item(tag, Guard(weak, [tag](TraversalEditor& self) {
                             self.AskText("Rename tag in every rule", "Name", tag, "Rename", [weak = self.weak_from_this(), tag](const std::string& to) {
                                 if (const auto editor = weak.lock()) {
                                     editor->Report(editor->m_document.RenameTag(tag, to));
                                 }
                             });
                         })));
    }
    items.push_back(ae::MenuItem::Submenu("Remove a tag", std::move(remove)));
    items.push_back(ae::MenuItem::Submenu("Rename a tag", std::move(rename)));
    ae::ShowMenu(items, x, y);
}

// ------------------------------------------------------------------------------------------------ dialogs

void TraversalEditor::AskText(const std::string& title, const std::string& label, const std::string& initial, const std::string& accept,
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

void TraversalEditor::AddRuleDialog(const int after) {
    const ae::Widget name = ae::TextInput("", "Name of the rule");
    const ae::Widget number = ae::TextInput("obstacle.height", "A number the rule reads");
    const ae::Widget low = ae::TextInput("", "empty: open");
    const ae::Widget high = ae::TextInput("", "empty: open");
    const ae::Widget tag = ae::TextInput("traversal", "A pose tag that serves it");
    ae::Widget form = ae::VBox(6.0);
    form.Padding(8.0);
    form.Add(Dim("A rule needs a first condition and a tag; add more afterwards."));
    form.Add(Row("Name", name, "What the game calls this way past an obstacle"));
    form.Add(Row("Number", number, "An obstacle.* or gap.* shape number, an env.* number or a graph parameter"));
    form.Add(Row("From", low, "The lowest value that fits, included; empty for no lower limit"));
    form.Add(Row("To", high, "The highest value that fits, included; empty for no upper limit"));
    form.Add(Row("Tag", tag, "A clip carrying this pose tag can be played for the rule"));
    const std::weak_ptr<TraversalEditor> weak = weak_from_this();
    ae::ShowDialog("Add Rule", form,
                   {{"Cancel", false, {}},
                    {"Add", true, Guard(weak, [after, name, number, low, high, tag](TraversalEditor& self) {
                         TraversalCondition condition;
                         condition.name = Trim(number.GetText());
                         if (!Trim(low.GetText()).empty()) {
                             condition.hasMin = ParseNumber(low.GetText(), condition.min);
                             if (!condition.hasMin) {
                                 self.SetStatus("\"From\" is not a number.", true);
                                 return;
                             }
                         }
                         if (!Trim(high.GetText()).empty()) {
                             condition.hasMax = ParseNumber(high.GetText(), condition.max);
                             if (!condition.hasMax) {
                                 self.SetStatus("\"To\" is not a number.", true);
                                 return;
                             }
                         }
                         self.Report(self.m_document.AddRule(after, Trim(name.GetText()), condition, Trim(tag.GetText())));
                     })}},
                   440.0F);
}

void TraversalEditor::ConditionDialog(const int rule, const int condition) {
    const auto& rules = m_document.Rules().rules;
    if (rule < 0 || rule >= static_cast<int>(rules.size())) {
        return;
    }
    const auto& conditions = rules[static_cast<std::size_t>(rule)].conditions;
    if (condition >= static_cast<int>(conditions.size())) {
        return;
    }
    TraversalCondition current;
    current.name = "obstacle.height";
    current.hasMin = true;
    if (condition >= 0) {
        current = conditions[static_cast<std::size_t>(condition)];
    }
    const ae::Widget number = ae::TextInput(current.name, "A number the rule reads");
    const ae::Widget low = ae::TextInput(current.hasMin ? FormatNumber(current.min) : "", "empty: open");
    const ae::Widget high = ae::TextInput(current.hasMax ? FormatNumber(current.max) : "", "empty: open");
    ae::Widget form = ae::VBox(6.0);
    form.Padding(8.0);
    std::string known;
    for (const std::string_view shape : ShapeNames()) {
        known += (known.empty() ? "" : ", ") + std::string(shape);
    }
    form.Add(Dim("Shape numbers: " + known));
    std::string environment;
    for (const std::string_view name : EnvironmentNames()) {
        environment += (environment.empty() ? "" : ", ") + std::string(name);
    }
    form.Add(Dim("Environment numbers: " + environment));
    form.Add(Row("Number", number, "A shape number, an environment number or a graph parameter"));
    form.Add(Row("From", low, "The lowest value that fits, included; empty for no lower limit"));
    form.Add(Row("To", high, "The highest value that fits, included; empty for no upper limit"));
    const std::weak_ptr<TraversalEditor> weak = weak_from_this();
    ae::ShowDialog(condition >= 0 ? "Edit Condition" : "Add Condition", form,
                   {{"Cancel", false, {}},
                    {"Apply", true, Guard(weak, [rule, condition, number, low, high](TraversalEditor& self) {
                         TraversalCondition value;
                         value.name = Trim(number.GetText());
                         if (!Trim(low.GetText()).empty() && !(value.hasMin = ParseNumber(low.GetText(), value.min))) {
                             self.SetStatus("\"From\" is not a number.", true);
                             return;
                         }
                         if (!Trim(high.GetText()).empty() && !(value.hasMax = ParseNumber(high.GetText(), value.max))) {
                             self.SetStatus("\"To\" is not a number.", true);
                             return;
                         }
                         const std::size_t index = static_cast<std::size_t>(rule);
                         self.Report(condition >= 0 ? self.m_document.SetCondition(index, static_cast<std::size_t>(condition), value)
                                                    : self.m_document.AddCondition(index, value));
                     })}},
                   520.0F);
}

void TraversalEditor::AddTagDialog(const int rule) {
    const std::weak_ptr<TraversalEditor> weak = weak_from_this();
    AskText("Add Tag", "Pose tag", {}, "Add", [weak, rule](const std::string& tag) {
        if (const auto editor = weak.lock()) {
            editor->Report(editor->m_document.AddTag(static_cast<std::size_t>(rule), tag));
        }
    });
}

// ------------------------------------------------------------------------------------------------ the project

std::vector<std::string> TraversalEditor::ProjectDatabases() const {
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

std::shared_ptr<const LibraryEntry> TraversalEditor::CheckedEntry() const {
    if (m_checkAgainst.empty() || !LoadProjectDatabaseIfMissing(m_checkAgainst)) {
        return nullptr;
    }
    const std::shared_ptr<PoseDatabaseLibrary> library = LoadedDatabases();
    return library ? library->Find(m_checkAgainst) : nullptr;
}

// ------------------------------------------------------------------------------------------------ saving and closing

void TraversalEditor::Save() {
    const DocumentResult result = m_document.Save();
    Changed();
    SetStatus(result.IsOk() ? "Saved." : result.message, !result.IsOk());
}

void TraversalEditor::RequestClose(std::function<void()> onClosed) {
    if (m_closeAsked) {
        return;
    }
    if (!m_document.IsDirty()) {
        onClosed();
        return;
    }
    m_closeAsked = true;
    m_onClosed = std::move(onClosed);
    const std::weak_ptr<TraversalEditor> weak = weak_from_this();
    ae::Widget content = ae::Label("These traversal rules have unsaved changes.");
    content.Padding(8.0);
    std::vector<ae::DialogButton> buttons;
    buttons.push_back({"Cancel", false, Guard(weak, [](TraversalEditor& self) { self.m_closeAsked = false; })});
    buttons.push_back({"Don't Save", false, Guard(weak, [](TraversalEditor& self) {
                           self.m_closeAsked = false;
                           if (self.m_onClosed) {
                               self.m_onClosed();
                           }
                       })});
    buttons.push_back({"Save", true, Guard(weak, [](TraversalEditor& self) {
                           self.m_closeAsked = false;
                           self.Save();
                           if (!self.m_document.IsDirty() && self.m_onClosed) {
                               self.m_onClosed();
                           }
                       })});
    ae::ShowDialog("Close Traversal Rules", content, std::move(buttons), 420.0F);
}

} // namespace AE::PoseDrive
