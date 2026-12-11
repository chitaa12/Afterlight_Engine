// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "posedrive_interaction_editor.h"

#include "posedrive_ae_clip.h"
#include "posedrive_api.h"
#include "posedrive_editor_io.h"
#include "posedrive_library_clips.h"
#include "posedrive_runtime_databases.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <numbers>
#include <sstream>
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
    if (!ParseNumber(text, value) || std::abs(value) > std::numeric_limits<float>::max()) {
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

template <class Float>
[[nodiscard]] std::string FormatNumberInput(const Float value) {
    char text[48];
    std::snprintf(text, sizeof(text), "%.*g", std::numeric_limits<Float>::max_digits10, static_cast<double>(value));
    return text;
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

[[nodiscard]] ae::Widget InspectorField(const std::string& name, const ae::Widget& widget, const std::string& tooltip = {}) {
    ae::Widget field = ae::VBox(2.0);
    field.Add(Dim(name).Tooltip(tooltip.empty() ? name : tooltip));
    field.Add(widget);
    return field;
}

/// A weak reference to `self`: a callback made with it does nothing once the editor is gone.
template <class F>
[[nodiscard]] auto Guard(const std::weak_ptr<InteractionEditor>& weak, F fn) {
    return [weak, fn = std::move(fn)](auto&&... args) {
        using Result = std::invoke_result_t<const F&, InteractionEditor&, decltype(args)&...>;
        if (const std::shared_ptr<InteractionEditor> self = weak.lock()) {
            return fn(*self, args...);
        }
        if constexpr (!std::is_void_v<Result>) {
            return Result{};
        }
    };
}

[[nodiscard]] std::string Point(const Math::Vector3& v) {
    return FormatNumber(v.x) + ", " + FormatNumber(v.y) + ", " + FormatNumber(v.z);
}

[[nodiscard]] std::filesystem::path FindTestSetupPath(const std::filesystem::path& assetPath) {
    const auto contentRoot = PathFromUtf8(ae::ContentRoot());
    const auto relative = assetPath.lexically_normal().lexically_relative(contentRoot.lexically_normal());
    if (relative.empty() || relative.is_absolute() || *relative.begin() == "..") {
        return {};
    }
    // Get the GUID from the editor's cached project index. The type is already established by Document::Open;
    // ListAssets would needlessly read each indexed file's header again.
    for (const auto& file : ae::ListFiles(PathToUtf8(relative.extension()))) {
        if (PathFromUtf8(file.path) == relative) {
            return InteractionTestSetupPath(contentRoot, file.guid);
        }
    }
    return {};
}

constexpr float kRoleColours[8][3] = {{0.95F, 0.45F, 0.30F}, {0.35F, 0.65F, 0.95F}, {0.45F, 0.85F, 0.45F}, {0.90F, 0.80F, 0.30F},
                                      {0.75F, 0.50F, 0.90F}, {0.30F, 0.85F, 0.85F}, {0.95F, 0.55F, 0.75F}, {0.70F, 0.70F, 0.70F}};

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

InteractionEditor::InteractionEditor(std::string path) : m_path(std::move(path)), m_document(MakeEditorIo()) {}

InteractionEditor::~InteractionEditor() = default;

bool InteractionEditor::Start() {
    const DocumentResult result = m_document.Open(PathFromUtf8(m_path));
    if (!result.IsOk()) {
        m_error = result.message;
        return false;
    }
    m_testSetupPath = FindTestSetupPath(PathFromUtf8(m_path));
    m_testSetup = LoadInteractionTestSetup(m_testSetupPath).value_or(InteractionTestSetup{});
    m_savedTestSetup = m_testSetup;
    m_libraries = ProjectLibraries();
    m_checkAgainst = m_document.Set().library;
    if (!m_checkAgainst.empty() && std::ranges::find(m_libraries, m_checkAgainst) == m_libraries.end()) {
        m_libraries.push_back(m_checkAgainst);   // named by the file, not found in the project: shown so, not dropped
    }
    PlacePartner();
    return true;
}

// ------------------------------------------------------------------------------------------------ widgets

ae::Widget InteractionEditor::Toolbar() {
    return BuildToolbar();
}

ae::Widget InteractionEditor::Body(const bool toolbar) {
    const std::weak_ptr<InteractionEditor> weak = weak_from_this();
    ae::Widget window = ae::VBox();
    if (toolbar) {
        ae::Widget bar = ae::Panel();
        bar.Add(BuildToolbar());
        window.Add(bar);
    }
#ifdef __ANDROID__
    // Landscape has width to show the test beside its result, not height for a dock
    // below the viewport. Give the other tools the entire page while they're open.
    auto sections = ae::Segmented({"Viewport", "Test", "Clips", "Roles", "Rules", "Problems"}, 0);
    sections.MinHeight(34.0);
    sections.Tooltip("Choose a page. Test also keeps the interactive preview beside its controls.");
    window.Add(sections);
    auto body = ae::HBox(4.0);
    auto preview = ae::Panel().Add(BuildPreviewPane());
    body.Add(preview, ae::Slot::Fill());
    auto testContent = ae::VBox();
    testContent.Add(BuildTestPane(), ae::Slot::Aligned(AE_ALIGN_FILL, AE_ALIGN_START).Margin(4.0F, 4.0F, 22.0F, 4.0F));
    auto test = ae::Panel().Add(ae::Scroll().Add(testContent.FixedWidth(292.0))).FixedWidth(322.0);
    test.Visible(false);
    body.Add(test);
    auto pages = ae::Stack();
    auto clipsContent = ae::VBox();
    clipsContent.Padding(12.0);
    clipsContent.Add(BuildClipsPane().FixedWidth(360.0));
    pages.Add(ae::Scroll().Add(clipsContent));
    pages.Add(BuildRolesPane());
    pages.Add(BuildRulesPane());
    pages.Add(BuildProblemsPane());
    pages.Visible(false);
    body.Add(pages, ae::Slot::Fill());
    sections.OnChanged(Guard(weak, [preview, test, pages](InteractionEditor& self, const ae::Event& event) {
        if (event.row < 0 || event.row > 5) return;
        auto view = preview;
        auto engineView = self.m_view.GetWidget();
        auto checks = test;
        auto stack = pages;
        view.Visible(event.row <= 1);
        // Engine views also composite outside the widget tree; do not leave
        // the old preview rectangle active when a full-width page replaces it.
        engineView.Visible(event.row <= 1);
        checks.Visible(event.row == 1);
        if (event.row >= 2) stack.Selected(event.row - 2);
        stack.Visible(event.row >= 2);
    }));
    window.Add(body, ae::Slot::Fill());
#else
    // Like the Level Editor: viewport grows into free space, with Details on the right and a dock below.
    ae::Widget centre = ae::SplitH();
    centre.Add(ae::Panel().Add(BuildPreviewPane()), ae::Slot::Pane(0.0F, 100.0F).Stretch(1.0F));
    m_detailsPane = ae::Panel();
    m_detailsPane.Add(BuildDetailsPane());
    centre.Add(m_detailsPane, ae::Slot::Pane(348.0F, 184.0F));

    ae::Widget dockPages = ae::Stack();
    dockPages.Add(BuildRolesPane());
    dockPages.Add(BuildRulesPane());
    dockPages.Add(BuildProblemsPane());
    m_authoringDock = ae::Panel();
    m_authoringDock.Add(dockPages).Visible(false);
    ae::Widget body = ae::SplitV();
    body.Add(centre, ae::Slot::Pane(0.0F, 112.0F).Stretch(1.0F));
    body.Add(m_authoringDock, ae::Slot::Pane(228.0F, 130.0F));
    window.Add(body, ae::Slot::Fill());

    ae::Widget dockBar = ae::HBox(6.0);
    dockBar.Padding(4.0);
    ae::Widget sections = ae::Segmented({"Viewport", "Roles", "Rules", "Problems"}, 0);
    sections.Tooltip("Open a dock panel below the viewport, or choose Viewport to close it.");
    sections.OnChanged(Guard(weak, [dockPages](InteractionEditor& self, const ae::Event& event) {
        if (event.row > 0) {
            ae::Widget pages = dockPages;
            pages.Selected(event.row - 1);
        }
        self.m_authoringDock.Visible(event.row > 0);
    }));
    dockBar.Add(sections, Centre());
    dockBar.Add(ae::HBox(), ae::Slot::Fill());
    ae::Widget details = ae::CheckBox("Details", true);
    details.Tooltip("Show Test and Clips beside the viewport.");
    details.OnChanged(Guard(weak, [](InteractionEditor& self, const ae::Event& event) {
        self.m_detailsPane.Visible(event.value > 0.0F);
    }));
    dockBar.Add(details, Centre());
    window.Add(dockBar);
#endif

    m_status = Dim("");
    m_status.Visible(false);
    window.Add(m_status, ae::Slot::Pad(4.0F));
    m_shownRevision = 0U;
    return window;
}

ae::Widget InteractionEditor::BuildToolbar() {
    const std::weak_ptr<InteractionEditor> weak = weak_from_this();
    ae::Widget row = ae::HBox(4.0);
    row.Padding(4.0);
    m_saveButton = ae::ToolButton("save", "Save the interaction and its test setup", "Save");
    m_saveButton.OnClick(Guard(weak, [](InteractionEditor& self) { self.Save(); }));
    row.Add(m_saveButton, Centre());
    m_undoButton = ae::ToolButton("undo", "Undo the last edit");
    m_undoButton.OnClick(Guard(weak, [](InteractionEditor& self) {
        if (self.m_document.Undo()) {
            self.Changed();
        }
    }));
    row.Add(m_undoButton, Centre());
    m_redoButton = ae::ToolButton("redo", "Redo");
    m_redoButton.OnClick(Guard(weak, [](InteractionEditor& self) {
        if (self.m_document.Redo()) {
            self.Changed();
        }
    }));
    row.Add(m_redoButton, Centre());
    m_variantNames.clear();
    for (const auto& variant : m_document.Variants().variants) {
        m_variantNames.push_back(variant.pair.id);
    }
    m_variantCombo = ae::Combo(m_variantNames, static_cast<int>(m_document.SelectedVariant()));
#ifdef __ANDROID__
    m_variantCombo.FixedWidth(148.0).Tooltip("Select an interaction variant");
    constexpr auto addVariantLabel = "New Variant";
    constexpr auto setupLabel = "Setup";
    constexpr auto exitsLabel = "Exits";
#else
    constexpr auto addVariantLabel = "Directed Variant";
    constexpr auto setupLabel = "Directed Setup";
    constexpr auto exitsLabel = "Directed Exits";
#endif
    m_variantCombo.OnChanged(Guard(weak, [](InteractionEditor& self, const ae::Event& event) {
        if (!self.m_syncingVariants && event.row >= 0 && self.m_document.SelectVariant(static_cast<std::size_t>(event.row))) {
            self.Changed();
        }
    }));
    m_variantLabel = ae::Label("Variant");
    m_variantLabel.Visible(m_variantNames.size() > 1U);
    m_variantCombo.Visible(m_variantNames.size() > 1U);
    row.Add(m_variantLabel, Centre());
    row.Add(m_variantCombo, Centre());

    m_addDirectedVariantButton = ae::ToolButton("plus", "Copy the current two-role variant as a new directed variant", addVariantLabel);
    m_addDirectedVariantButton.OnClick(Guard(weak, [](InteractionEditor& self) { self.AddDirectedVariantDialog(); }));
    m_addDirectedVariantButton.Enabled(m_document.Set().roles.size() == 2U);
    row.Add(m_addDirectedVariantButton, Centre());
    m_directedSetupButton = ae::ToolButton("settings", "Roles, placement anchor and approach tolerances", setupLabel);
    m_directedSetupButton.OnClick(Guard(weak, [](InteractionEditor& self) { self.DirectedSetupDialog(); }));
    const bool directed = m_document.Variants().variants[m_document.SelectedVariant()].directed.has_value();
    m_directedSetupButton.Visible(directed);
    row.Add(m_directedSetupButton, Centre());
    m_directedExitsButton = ae::ToolButton("settings", "What each role does when the variant completes or is interrupted", exitsLabel);
    m_directedExitsButton.OnClick(Guard(weak, [](InteractionEditor& self) { self.ShowDirectedExitsMenu(); }));
    m_directedExitsButton.Visible(directed);
    row.Add(m_directedExitsButton, Centre());
    return row;
}

ae::Widget InteractionEditor::BuildRolesPane() {
    const std::weak_ptr<InteractionEditor> weak = weak_from_this();
    ae::Widget column = ae::VBox(4.0);
    column.Padding(8.0);
    ae::Widget header = ae::HBox(4.0);
    header.Add(Heading("Roles"), ae::Slot::Aligned(AE_ALIGN_FILL, AE_ALIGN_CENTER).Stretch(1.0F));
    ae::Widget add = ae::ToolButton("plus", "Add a role", "Role");
    add.OnClick(Guard(weak, [](InteractionEditor& self) {
        const std::weak_ptr<InteractionEditor> again = self.weak_from_this();
        self.AskText("Add Role", "Name", {}, "Add", [again](const std::string& id) {
            if (const auto editor = again.lock()) {
                editor->Report(editor->m_document.AddRole(id));
            }
        });
    }));
    header.Add(add, Centre());
    column.Add(header);
    column.Add(Dim("Click a role cell to edit its clip, anchor or contacts."));
    m_roles.Columns({{"role", "Role", 97.0F, 60.0F, AE_ALIGN_START},
                     {"clip", "Clip", 81.0F, 55.0F, AE_ALIGN_START},
                     {"anchor", "Anchor", 100.0F, 70.0F, AE_ALIGN_START},
                     {"contacts", "Contacts", 66.0F, 50.0F, AE_ALIGN_START},
                     {"test", "Match", 80.0F, 65.0F, AE_ALIGN_START}});
    m_roles.Cells(Guard(weak, [](InteractionEditor& self, const int row, const int col) { return self.RoleCell(row, col); }));
    m_roles.Sortable(false);
    m_roles.OnCellClick(Guard(weak, [](InteractionEditor& self, const ae::Event& event) { self.RoleClicked(event.row, event.column, event.x, event.y); }));
    m_roles.OnContext(Guard(weak, [](InteractionEditor& self, const ae::Event& event) { self.ShowRoleMenu(event.row, event.x, event.y); }));
    column.Add(m_roles, ae::Slot::Fill());
    return column;
}

ae::Widget InteractionEditor::BuildRulesPane() {
    const std::weak_ptr<InteractionEditor> weak = weak_from_this();
    ae::Widget column = ae::VBox(4.0);
    column.Padding(8.0);
    // One scrollable table at a time. Both must still be actionable when they have zero rows.
    ae::Widget header = ae::HBox(4.0);
    ae::Widget selector = ae::Segmented({"Conditions", "Contact links"}, 0);
    header.Add(selector, Centre());
    header.Add(ae::HBox(), ae::Slot::Fill());
    ae::Widget add = ae::ToolButton("plus", "Add to the visible list", "Add condition");
    header.Add(add, Centre());
    column.Add(header);
    ae::Widget pages = ae::Stack();
    ae::Widget conditionsPage = ae::VBox(3.0);
    m_conditionsHint = Dim("");
    conditionsPage.Add(m_conditionsHint);
    m_conditions.Columns({{"name", "Number", 150.0F, 80.0F, AE_ALIGN_START}, {"range", "Range", 170.0F, 80.0F, AE_ALIGN_START}});
    m_conditions.Cells(Guard(weak, [](InteractionEditor& self, const int row, const int col) { return self.ConditionCell(row, col); }));
    m_conditions.Sortable(false);
    const auto conditionActions = Guard(weak, [](InteractionEditor& self, const ae::Event& event) { self.ShowConditionMenu(event.row, event.x, event.y); });
    m_conditions.OnCellClick(conditionActions).OnContext(conditionActions);
    conditionsPage.Add(m_conditions, ae::Slot::Fill());
    pages.Add(conditionsPage);

    ae::Widget linksPage = ae::VBox(3.0);
    m_linksHint = Dim("");
    linksPage.Add(m_linksHint);
    m_links.Columns({{"from", "From", 120.0F, 60.0F, AE_ALIGN_START}, {"to", "To", 120.0F, 60.0F, AE_ALIGN_START}, {"weight", "Weight", 60.0F, 40.0F, AE_ALIGN_END}});
    m_links.Cells(Guard(weak, [](InteractionEditor& self, const int row, const int col) { return self.LinkCell(row, col); }));
    m_links.Sortable(false);
    const auto linkActions = Guard(weak, [](InteractionEditor& self, const ae::Event& event) { self.ShowLinkMenu(event.row, event.x, event.y); });
    m_links.OnCellClick(linkActions).OnContext(linkActions);
    linksPage.Add(m_links, ae::Slot::Fill());
    ae::Widget correction = ae::HBox(6.0);
    m_correctionLabel = Dim("", "regular");
    correction.Add(m_correctionLabel, ae::Slot::Aligned(AE_ALIGN_FILL, AE_ALIGN_CENTER).Stretch(1.0F));
    ae::Widget edit = ae::ToolButton("settings", "Adjust when the roles move into their contact anchors", "Correction");
    edit.OnClick(Guard(weak, [](InteractionEditor& self) { self.CorrectionDialog(); }));
    correction.Add(edit, Centre());
    linksPage.Add(correction);
    pages.Add(linksPage);
    column.Add(pages, ae::Slot::Fill());
    // Dispatch against the visible page, including when the selected list is empty.
    add.OnClick(Guard(weak, [pages](InteractionEditor& self) {
        if (pages.SelectedIndex() == 1) {
            self.LinkDialog(-1);
        } else {
            self.ConditionDialog(-1);
        }
    }));
    selector.OnChanged(Guard(weak, [pages, add](InteractionEditor&, const ae::Event& event) {
        ae::Widget stack = pages;
        ae::Widget button = add;
        stack.Selected(event.row == 1 ? 1 : 0);
        button.Text(event.row == 1 ? "Add link" : "Add condition");
    }));
    return column;
}

ae::Widget InteractionEditor::BuildPreviewPane() {
    const std::weak_ptr<InteractionEditor> weak = weak_from_this();
    ae::Widget column = ae::VBox(2.0);
    ae::Widget tools = ae::HBox(6.0);
    tools.Padding(4.0);
    ae::Widget frame = ae::ToolButton("focus", "Frame both test positions", "Frame");
    frame.OnClick(Guard(weak, [](InteractionEditor& self) { self.FramePreview(); }));
    tools.Add(frame, Centre());
    ae::Widget placement = ae::Combo({"Test positions", "Matched placement"}, m_previewMatched ? 1 : 0);
    placement.Tooltip("Test positions move the roles independently. Matched placement shows the authored anchors and contact correction.");
    placement.OnChanged(Guard(weak, [](InteractionEditor& self, const ae::Event& event) {
        self.m_previewMatched = event.row == 1;
    }));
    tools.Add(placement, Centre());
    tools.Add(Dim("Drag to orbit  |  Pinch or scroll to zoom"), ae::Slot::Aligned(AE_ALIGN_FILL, AE_ALIGN_CENTER).Stretch(1.0F));
    column.Add(tools);
    if (m_view) {
        column.Add(m_view.GetWidget(), ae::Slot::Fill());
    } else {
        column.Add(Dim("The editor cannot show a 3D preview."), ae::Slot::Fill());
    }
    ae::Widget transport = ae::HBox(6.0);
    transport.Padding(4.0);
    m_playButton = ae::ToolButton("pause", "Play or pause the clips");
    m_playButton.OnClick(Guard(weak, [](InteractionEditor& self) { self.m_playing = !self.m_playing; }));
    transport.Add(m_playButton, Centre());
    m_scrubber = ae::Slider(0.0, 1.0, 0.0);
    m_scrubber.OnChanged(Guard(weak, [](InteractionEditor& self, const ae::Event& event) {
        self.m_seeking = true;
        double duration = 0.0;
        for (const auto& clip : self.m_previewClips) {
            duration = clip ? std::max(duration, clip->Duration()) : duration;
        }
        self.m_time = static_cast<double>(event.value) * duration;
    }));
    m_scrubber.OnCommit(Guard(weak, [](InteractionEditor& self, const ae::Event&) { self.m_seeking = false; }));
    transport.Add(m_scrubber, ae::Slot::Aligned(AE_ALIGN_FILL, AE_ALIGN_CENTER).Stretch(1.0F));
    m_clock = Dim("0.00 / 0.00 s", "regular");
    transport.Add(m_clock, Centre());
    column.Add(transport);
    return column;
}

ae::Widget InteractionEditor::BuildClipsPane() {
    const std::weak_ptr<InteractionEditor> weak = weak_from_this();
    ae::Widget column = ae::VBox(6.0);
    column.Padding(8.0);
    std::vector<std::string> items{"(none)"};
    items.insert(items.end(), m_libraries.begin(), m_libraries.end());
    const auto chosen = std::ranges::find(m_libraries, m_checkAgainst);
    m_libraryCombo = ae::Combo(items, chosen == m_libraries.end() ? 0 : static_cast<int>(chosen - m_libraries.begin()) + 1);
    m_libraryCombo.OnChanged(Guard(weak, [](InteractionEditor& self, const ae::Event& event) {
        const int index = event.row - 1;
        const std::string chosen = index >= 0 && index < static_cast<int>(self.m_libraries.size()) ? self.m_libraries[static_cast<std::size_t>(index)] : std::string{};
        // Kept in the interaction (saved with it), so a node needs only the interaction.
        self.Report(self.m_document.SetLibrary(chosen));
    }));
    column.Add(InspectorField("Animation library", m_libraryCombo, "Saved with the interaction and used to validate role clips."));
    m_clipRows = ae::VBox(6.0);
    column.Add(m_clipRows);
    m_previewNote = Dim("");
    column.Add(m_previewNote);
    return column;
}

ae::Widget InteractionEditor::BuildDetailsPane() {
    const auto weak = weak_from_this();
    ae::Widget inspector = ae::VBox(4.0);
    ae::Widget header = ae::HBox(6.0);
    header.Padding(4.0);
    header.Add(Heading("Details"), Centre());
    ae::Widget tabs = ae::Segmented({"Test", "Clips"}, 0);
    header.Add(tabs, ae::Slot::Aligned(AE_ALIGN_FILL, AE_ALIGN_CENTER).Stretch(1.0F));
    inspector.Add(header);
    ae::Widget pages = ae::Stack();
    // The scroll box fills the panel, but uses its child's measured width as a minimum. Keep that demand
    // below the splitter minimum so a long clip name or test result never pushes controls off-screen.
    pages.Add(ae::Scroll().Add(BuildTestPane().FixedWidth(164.0)));
    pages.Add(ae::Scroll().Add(BuildClipsPane().FixedWidth(164.0)));
    tabs.OnChanged(Guard(weak, [pages](InteractionEditor&, const ae::Event& event) {
        ae::Widget stack = pages;
        stack.Selected(event.row);
    }));
    inspector.Add(pages, ae::Slot::Fill());
    return inspector;
}

ae::Widget InteractionEditor::BuildTestPane() {
    const std::weak_ptr<InteractionEditor> weak = weak_from_this();
    ae::Widget column = ae::VBox(6.0);
    column.Padding(8.0);
    ae::Widget leaderControls = ae::VBox(4.0);
    m_testState = Dim("");
    m_testState.Tooltip("Save stores test values in project data, separate from authored role anchors and rules.");
    leaderControls.Add(m_testState);
    leaderControls.Add(Heading("Leader"));
    ae::Widget partnerControls = ae::VBox(4.0);
    partnerControls.Add(Heading("Partner"));
    const auto field = [&](const std::string& label, const int part) {
        const float value = part == 0 ? m_testSetup.leader.position.x : part == 1 ? m_testSetup.leader.position.z : m_testSetup.leader.yaw;
        ae::Widget input = ae::TextInput(FormatNumberInput(value), "0");
        input.OnChanged(Guard(weak, [part](InteractionEditor& self, const ae::Event& event) {
            self.SetStatus({});
            float parsed = 0.0F;
            self.m_invalidLeaderFields[static_cast<std::size_t>(part)] = !ParseFloat(event.text, parsed);
            if (self.m_invalidLeaderFields[static_cast<std::size_t>(part)]) {
                self.m_testStale = true;
                return;
            }
            (part == 0 ? self.m_testSetup.leader.position.x : part == 1 ? self.m_testSetup.leader.position.z : self.m_testSetup.leader.yaw) = parsed;
            self.PlacePartner();
            self.m_testStale = true;
        }));
        leaderControls.Add(Row(label, input));
    };
    field("X (m)", 0);
    field("Z (m)", 1);
    field("Yaw (rad)", 2);
    const auto slider = [&](const std::string& label, const double low, const double high, const double value, ae::Widget InteractionEditor::*readout,
                            const std::function<void(InteractionEditor&, float)>& set) {
        ae::Widget input = ae::Slider(low, high, value);
        input.OnChanged(Guard(weak, [set](InteractionEditor& self, const ae::Event& event) {
            self.SetStatus({});
            set(self, static_cast<float>(event.value));
            self.PlacePartner();
            self.m_testStale = true;
        }));
        this->*readout = Dim("");
        ae::Widget line = ae::HBox(6.0);
        (this->*readout).FixedWidth(62.0);
        line.Add(input, ae::Slot::Aligned(AE_ALIGN_FILL, AE_ALIGN_CENTER).Stretch(1.0F));
        line.Add(this->*readout, Centre());
        partnerControls.Add(InspectorField(label, line));
    };
    slider("Partner distance", 0.0, InteractionTestSetup::kMaximumDistance, m_testSetup.distance, &InteractionEditor::m_distanceLabel, [](InteractionEditor& self, const float v) { self.m_testSetup.distance = v; });
    slider("Partner bearing", -InteractionTestSetup::kMaximumAngle, InteractionTestSetup::kMaximumAngle, m_testSetup.bearing, &InteractionEditor::m_bearingLabel, [](InteractionEditor& self, const float v) { self.m_testSetup.bearing = v; });
    slider("Partner facing", -InteractionTestSetup::kMaximumAngle, InteractionTestSetup::kMaximumAngle, m_testSetup.facing, &InteractionEditor::m_facingLabel, [](InteractionEditor& self, const float v) { self.m_testSetup.facing = v; });
    ae::Widget result = ae::HBox(4.0);
    m_testResult = Heading("");
    result.Add(m_testResult, ae::Slot::Aligned(AE_ALIGN_FILL, AE_ALIGN_CENTER).Stretch(1.0F));
    ae::Widget why = ae::ToolButton("info", "Explain the live test result", "Why?");
    why.OnClick(Guard(weak, [](InteractionEditor& self) { self.ShowTestResult(); }));
    result.Add(why, Centre());
    column.Add(result);
    column.Add(ae::Separator());
    column.Add(leaderControls);
    column.Add(ae::Separator());
    column.Add(partnerControls);
    PlacePartner();
    m_numberRows = ae::VBox(4.0);
    column.Add(m_numberRows);
    return column;
}

ae::Widget InteractionEditor::BuildProblemsPane() {
    const std::weak_ptr<InteractionEditor> weak = weak_from_this();
    ae::Widget column = ae::VBox(4.0);
    column.Padding(8.0);
    column.Add(Heading("Problems"));
#ifdef __ANDROID__
    column.Add(Dim("Checked against the animation library in Clips."));
#else
    column.Add(Dim("Checked against the animation library in Details > Clips."));
#endif
    m_problemSummary = Dim("");
    column.Add(m_problemSummary);
    m_problems.Columns({{"problem", "What", 640.0F, 120.0F, AE_ALIGN_START}});
    m_problems.Cells(Guard(weak, [](InteractionEditor& self, const int row, const int) -> std::string {
        if (row < 0 || row >= static_cast<int>(self.m_problemList.size())) {
            return {};
        }
        return self.m_problemList[static_cast<std::size_t>(row)].text;
    }));
    m_problems.Sortable(false);
    column.Add(m_problems, ae::Slot::Fill());
    return column;
}

std::vector<ae::MenuItem> InteractionEditor::Menus() {
    const std::weak_ptr<InteractionEditor> weak = weak_from_this();
    std::vector<ae::MenuItem> menus;
    menus.push_back(ae::MenuItem::Submenu(
        "File", {ae::MenuItem::Item("Save", Guard(weak, [](InteractionEditor& self) { self.Save(); }), "Ctrl+S", "save")}));
    menus.push_back(ae::MenuItem::Submenu(
        "Edit", {ae::MenuItem::Item("Undo", Guard(weak, [](InteractionEditor& self) {
                     if (self.m_document.Undo()) {
                         self.Changed();
                     }
                 }), "Ctrl+Z", "undo"),
                 ae::MenuItem::Item("Redo", Guard(weak, [](InteractionEditor& self) {
                     if (self.m_document.Redo()) {
                         self.Changed();
                     }
                 }), "Ctrl+Y", "redo")}));
    menus.push_back(ae::MenuItem::Submenu(
        "Help", {ae::MenuItem::Item("An interaction is what characters do together: each role plays a clip.", {}).Disabled(),
                 ae::MenuItem::Item("Links say which contacts meet; the followers are moved to the leader's.", {}).Disabled()}));
    return menus;
}

// ------------------------------------------------------------------------------------------------ frame

void InteractionEditor::Frame() {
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
    if (const bool dirty = Dirty(); dirty != m_shownDirty) {
        m_shownDirty = dirty;
        if (m_onDirty) {
            m_onDirty(m_shownDirty);
        }
    }
}

void InteractionEditor::SetStatus(const std::string& text, const bool problem) {
    if (m_status) {
        m_status.Text(text).Color(problem ? "error" : "dim").Visible(!text.empty());
    }
}

void InteractionEditor::Report(const std::string& refusal) {
    if (refusal.empty()) {
        Changed();
        SetStatus({});
    } else {
        SetStatus(refusal, true);
    }
}

std::vector<std::string> InteractionEditor::GraphNumbersRead() const {
    std::vector<std::string> names;
    for (const TraversalCondition& condition : m_document.Set().start) {
        if (!IsPartnerName(condition.name) && std::ranges::find(names, condition.name) == names.end()) {
            names.push_back(condition.name);
        }
    }
    return names;
}

void InteractionEditor::Refresh() {
    m_saveButton.Enabled(Dirty());
    m_undoButton.Enabled(m_document.CanUndo());
    m_redoButton.Enabled(m_document.CanRedo());
    if (m_shownRevision == m_revision && !m_testStale) {
        return;
    }
    if (m_shownRevision != m_revision) {
        m_shownRevision = m_revision;
        std::vector<std::string> names;
        for (const auto& variant : m_document.Variants().variants) {
            names.push_back(variant.pair.id);
        }
        m_syncingVariants = true;
        if (names != m_variantNames) {
            m_variantNames = std::move(names);
            m_variantCombo.Items(m_variantNames);
        }
        const auto selected = static_cast<int>(m_document.SelectedVariant());
        if (m_variantCombo.SelectedIndex() != selected) {
            m_variantCombo.Selected(selected);
        }
        m_syncingVariants = false;
        m_variantLabel.Visible(m_variantNames.size() > 1U);
        m_variantCombo.Visible(m_variantNames.size() > 1U);
        m_addDirectedVariantButton.Enabled(m_document.Set().roles.size() == 2U);
        const bool directed = m_document.Variants().variants[m_document.SelectedVariant()].directed.has_value();
        m_directedSetupButton.Visible(directed);
        m_directedExitsButton.Visible(directed);
        std::string structure;
        for (const std::string& name : GraphNumbersRead()) {
            structure += name + ";";
        }
        if (structure != m_structure || m_structure.empty()) {
            m_structure = structure.empty() ? ";" : structure;
            RebuildNumbersStrip();
        }
        const std::vector<std::string> clips = LibraryClips();
        const bool checked = !m_checkAgainst.empty() && !clips.empty();
        m_problemList = checked ? m_document.Problems([&clips](const std::string& clip) { return std::ranges::find(clips, clip) != clips.end(); })
                                : m_document.Problems();
        m_problems.Rows(static_cast<int>(m_problemList.size())).Refresh();
        std::string summary = m_problemList.empty() ? "No problems." : std::to_string(m_problemList.size()) + " to look at.";
        if (!m_checkAgainst.empty() && clips.empty()) {
            summary += " The library " + m_checkAgainst + " has no clips or cannot be read, so the clips were not checked.";
        }
        m_problemSummary.Text(summary);
        const CorrectionWindow& window = m_document.Set().correction;
        m_correctionLabel.Text("Correction window: " + FormatNumber(window.from) + " .. " + FormatNumber(window.to) + " of the clip");
        m_conditionsHint.Text(m_document.Set().start.empty() ? "No conditions. Any starting position is allowed." : "All conditions must pass. Select a row to edit.");
        m_linksHint.Text(m_document.Set().links.empty() ? "No links. Add a link to align two role contacts." : "Select a link to edit its contacts or weight.");
        m_conditions.Rows(static_cast<int>(m_document.Set().start.size())).Refresh();
        m_links.Rows(static_cast<int>(m_document.Set().links.size())).Refresh();
    }
    m_testStale = false;
    RunTest();
    m_roles.Rows(static_cast<int>(m_document.Set().roles.size())).Refresh();
}

void InteractionEditor::RebuildNumbersStrip() {
    const std::weak_ptr<InteractionEditor> weak = weak_from_this();
    m_numberRows.Clear();
    const std::vector<std::string> names = GraphNumbersRead();
    // Changing variants rebuilds these inputs; keep the valid values for other variants.
    m_invalidGraphNumbers.clear();
    for (const std::string& name : names) {
        const auto found = m_testSetup.graphNumbers.find(name);
        ae::Widget field = ae::TextInput(found == m_testSetup.graphNumbers.end() ? std::string{} : FormatNumberInput(found->second), "not set");
        field.OnChanged(Guard(weak, [name](InteractionEditor& self, const ae::Event& event) {
            self.SetStatus({});
            double value = 0.0;
            if (ParseNumber(event.text, value)) {
                self.m_testSetup.graphNumbers[name] = value;
                self.m_invalidGraphNumbers.erase(name);
            } else if (Trim(event.text).empty()) {
                self.m_testSetup.graphNumbers.erase(name);
                self.m_invalidGraphNumbers.erase(name);
            } else {
                self.m_invalidGraphNumbers.insert(name);
            }
            self.m_testStale = true;
        }));
        m_numberRows.Add(Row(name, field, "A number of the graph a start condition reads"));
    }
}

void InteractionEditor::RunTest() {
    m_test = m_document.Test(m_testSetup.leader, m_partner, [this](const std::string& name, double& out) {
        const auto found = m_testSetup.graphNumbers.find(name);
        if (found == m_testSetup.graphNumbers.end()) {
            return false;
        }
        out = found->second;
        return true;
    });
    std::string text;
    if (!m_test.problem.empty()) {
        text = m_test.problem;
    } else if (!m_test.fits) {
        text = "It does not fit where they stand: " + m_test.reason + ".";
    } else {
        text = "It fits (margin " + FormatNumber(m_test.margin) + ").";
    }
    const bool invalid = HasInvalidTestInput();
    m_testState.Text(invalid ? "Fix invalid test values" : m_testSetup != m_savedTestSetup ? "Unsaved test values" : "No unsaved test values");
    m_testResult.Text(invalid ? "Invalid input" : !m_test.problem.empty() ? "Test unavailable" : m_test.fits ? "Match" : "No match")
        .Tooltip(invalid ? "Correct the test numbers first." : text).Color(!invalid && m_test.fits && m_test.problem.empty() ? "text" : "error");
}

void InteractionEditor::ShowTestResult() {
    const bool invalid = HasInvalidTestInput();
    const std::string reason = invalid ? "Correct the invalid numbers in Test before relying on this result."
        : !m_test.problem.empty() ? m_test.problem
        : !m_test.fits ? m_test.reason
        : "All start conditions passed. Match margin: " + FormatNumber(m_test.margin) + ".";
    ae::Widget content = ae::VBox(4.0);
    content.Padding(8.0);
    // ae::Label is single-line. Use separate rows, inside a scroll area, so a phone does not need hover
    // to inspect a long failure reason. Keep user-authored UTF-8 names intact.
    std::istringstream words(reason);
    std::string line;
    for (std::string word; words >> word;) {
        if (!line.empty() && line.size() + word.size() + 1U > 35U) {
            content.Add(ae::Label(line));
            line.clear();
        }
        if (!line.empty()) line += " ";
        line += word;
    }
    if (!line.empty()) content.Add(ae::Label(line));
    ae::ShowDialog("Placement test result", content, {{"Close", true, {}}}, 360.0F);
}

// ------------------------------------------------------------------------------------------------ the tables

std::string InteractionEditor::RoleCell(const int row, const int column) const {
    const auto& roles = m_document.Set().roles;
    if (row < 0 || row >= static_cast<int>(roles.size())) {
        return {};
    }
    const InteractionRole& role = roles[static_cast<std::size_t>(row)];
    switch (column) {
    case 0:
        return role.id + (role.id == LeaderOf(m_document.Set()).id ? " (leader)" : "");
    case 1:
        return role.clip;
    case 2:
        return FormatNumber(role.anchor.position.x) + ", " + FormatNumber(role.anchor.position.y) + ", " + FormatNumber(role.anchor.position.z) + ", " + FormatNumber(role.anchor.yaw);
    case 3: {
        std::string text;
        for (const InteractionContact& contact : role.contacts) {
            text += (text.empty() ? "" : ", ") + contact.id;
        }
        return text.empty() ? "none" : text;
    }
    default:
        break;
    }
    if (!m_test.placed || static_cast<std::size_t>(row) >= m_test.places.size()) {
        return m_test.fits ? std::string{} : m_test.reason;
    }
    const PlanarPose& place = m_test.places[static_cast<std::size_t>(row)];
    return "match at " + FormatNumber(place.position.x) + ", " + FormatNumber(place.position.z) + " (off by " + FormatNumber(m_test.residuals[static_cast<std::size_t>(row)]) + " m)";
}

std::string InteractionEditor::ConditionCell(const int row, const int column) const {
    const auto& start = m_document.Set().start;
    if (row < 0 || row >= static_cast<int>(start.size())) {
        return {};
    }
    const TraversalCondition& condition = start[static_cast<std::size_t>(row)];
    if (column == 0) {
        return condition.name;
    }
    if (condition.hasMin && condition.hasMax) {
        return FormatNumber(condition.min) + " .. " + FormatNumber(condition.max);
    }
    return condition.hasMin ? "from " + FormatNumber(condition.min) : "up to " + FormatNumber(condition.max);
}

std::string InteractionEditor::LinkCell(const int row, const int column) const {
    const auto& links = m_document.Set().links;
    if (row < 0 || row >= static_cast<int>(links.size())) {
        return {};
    }
    const ContactLink& link = links[static_cast<std::size_t>(row)];
    if (column == 0) {
        return link.fromRole + "." + link.fromContact;
    }
    return column == 1 ? link.toRole + "." + link.toContact : FormatNumber(link.weight);
}

void InteractionEditor::RoleClicked(const int row, const int column, const float x, const float y) {
    if (row < 0 || row >= static_cast<int>(m_document.Set().roles.size())) {
        return;
    }
    switch (column) {
    case 0:
        ShowRoleMenu(row, x, y);
        break;
    case 1:
        ShowClipMenu(row, x, y);
        break;
    case 2:
        AnchorDialog(row);
        break;
    case 3:
        ShowContactsMenu(row, x, y);
        break;
    default:
        break;
    }
}

void InteractionEditor::ShowRoleMenu(const int row, const float x, const float y) {
    const auto& roles = m_document.Set().roles;
    if (row < 0 || row >= static_cast<int>(roles.size())) {
        return;
    }
    const std::weak_ptr<InteractionEditor> weak = weak_from_this();
    const std::size_t index = static_cast<std::size_t>(row);
    std::vector<ae::MenuItem> items;
    items.push_back(ae::MenuItem::Item("Rename...", Guard(weak, [index](InteractionEditor& self) {
                        const auto& all = self.m_document.Set().roles;
                        if (index >= all.size()) {
                            return;
                        }
                        self.AskText("Rename role", "Name", all[index].id, "Rename", [weak = self.weak_from_this(), index](const std::string& name) {
                            if (const auto editor = weak.lock()) {
                                editor->Report(editor->m_document.RenameRole(index, name));
                            }
                        });
                    }), "", "settings"));
    items.push_back(ae::MenuItem::Item("Make the leader", Guard(weak, [index](InteractionEditor& self) {
                        const auto& all = self.m_document.Set().roles;
                        if (index < all.size()) {
                            self.Report(self.m_document.SetLeader(all[index].id));
                        }
                    })));
    items.push_back(ae::MenuItem::Sep());
    ae::MenuItem remove = ae::MenuItem::Item("Remove", Guard(weak, [index](InteractionEditor& self) { self.Report(self.m_document.RemoveRole(index)); }), "", "trash");
    remove.enabled = roles.size() > kMinimumInteractionRoles;
    items.push_back(std::move(remove));
    ae::ShowMenu(items, x, y);
}

void InteractionEditor::ShowClipMenu(const int row, const float x, const float y) {
    const auto& roles = m_document.Set().roles;
    if (row < 0 || row >= static_cast<int>(roles.size())) {
        return;
    }
    const std::weak_ptr<InteractionEditor> weak = weak_from_this();
    const std::size_t index = static_cast<std::size_t>(row);
    std::vector<ae::MenuItem> items;
    items.push_back(ae::MenuItem::Item("Type a name...", Guard(weak, [index](InteractionEditor& self) {
                        const auto& all = self.m_document.Set().roles;
                        if (index >= all.size()) {
                            return;
                        }
                        self.AskText("Clip of " + all[index].id, "Clip name", all[index].clip, "Apply", [weak = self.weak_from_this(), index](const std::string& name) {
                            if (const auto editor = weak.lock()) {
                                editor->Report(editor->m_document.SetRoleClip(index, name));
                            }
                        });
                    }), "", "settings"));
    const std::vector<std::string> clips = LibraryClips();
    if (clips.empty()) {
        items.push_back(ae::MenuItem::Item("Choose an animation library in the Preview to pick from its clips.", {}).Disabled());
    } else {
        items.push_back(ae::MenuItem::Sep());
        for (const std::string& clip : clips) {
            items.push_back(ae::MenuItem::Item(clip, Guard(weak, [index, clip](InteractionEditor& self) { self.Report(self.m_document.SetRoleClip(index, clip)); }), "", "anim_clip"));
        }
    }
    ae::ShowMenu(items, x, y);
}

void InteractionEditor::ShowContactsMenu(const int row, const float x, const float y) {
    const auto& roles = m_document.Set().roles;
    if (row < 0 || row >= static_cast<int>(roles.size())) {
        return;
    }
    const std::weak_ptr<InteractionEditor> weak = weak_from_this();
    const std::size_t index = static_cast<std::size_t>(row);
    std::vector<ae::MenuItem> items;
    items.push_back(ae::MenuItem::Item("Add a contact...", Guard(weak, [row](InteractionEditor& self) { self.ContactDialog(row, -1); }), "", "plus"));
    std::vector<ae::MenuItem> edit;
    std::vector<ae::MenuItem> remove;
    for (std::size_t i = 0U; i < roles[index].contacts.size(); ++i) {
        const std::string text = roles[index].contacts[i].id + " (" + Point(roles[index].contacts[i].position) + ")";
        const int contact = static_cast<int>(i);
        edit.push_back(ae::MenuItem::Item(text, Guard(weak, [row, contact](InteractionEditor& self) { self.ContactDialog(row, contact); })));
        remove.push_back(ae::MenuItem::Item(text, Guard(weak, [index, i](InteractionEditor& self) { self.Report(self.m_document.RemoveContact(index, i)); })));
    }
    items.push_back(ae::MenuItem::Submenu("Edit a contact", std::move(edit)));
    items.push_back(ae::MenuItem::Submenu("Remove a contact", std::move(remove)));
    ae::ShowMenu(items, x, y);
}

void InteractionEditor::ShowConditionMenu(const int row, const float x, const float y) {
    if (row < 0 || static_cast<std::size_t>(row) >= m_document.Set().start.size()) return;
    const auto weak = weak_from_this();
    ae::ShowMenu({ae::MenuItem::Item("Edit condition...", Guard(weak, [row](InteractionEditor& self) { self.ConditionDialog(row); })),
                  ae::MenuItem::Item("Remove condition", Guard(weak, [row](InteractionEditor& self) {
                      self.Report(self.m_document.RemoveStartCondition(static_cast<std::size_t>(row)));
                  }))}, x, y);
}

void InteractionEditor::ShowLinkMenu(const int row, const float x, const float y) {
    if (row < 0 || static_cast<std::size_t>(row) >= m_document.Set().links.size()) return;
    const auto weak = weak_from_this();
    ae::ShowMenu({ae::MenuItem::Item("Edit link...", Guard(weak, [row](InteractionEditor& self) { self.LinkDialog(row); })),
                  ae::MenuItem::Item("Remove link", Guard(weak, [row](InteractionEditor& self) {
                      self.Report(self.m_document.RemoveLink(static_cast<std::size_t>(row)));
                  }))}, x, y);
}

// ------------------------------------------------------------------------------------------------ dialogs

void InteractionEditor::AskText(const std::string& title, const std::string& label, const std::string& initial, const std::string& accept,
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

void InteractionEditor::AnchorDialog(const int role) {
    const auto& roles = m_document.Set().roles;
    if (role < 0 || role >= static_cast<int>(roles.size())) {
        return;
    }
    const PlanarPose& anchor = roles[static_cast<std::size_t>(role)].anchor;
    const ae::Widget x = ae::TextInput(FormatNumberInput(anchor.position.x), "0");
    const ae::Widget y = ae::TextInput(FormatNumberInput(anchor.position.y), "0");
    const ae::Widget z = ae::TextInput(FormatNumberInput(anchor.position.z), "0");
    const ae::Widget yaw = ae::TextInput(FormatNumberInput(anchor.yaw), "radians");
    ae::Widget form = ae::VBox(6.0);
    form.Padding(8.0);
    form.Add(Dim("Where the clip is built around, in the clip's own root frame (x right, y up, z ahead, yaw in radians)."));
    form.Add(Row("x", x));
    form.Add(Row("y", y));
    form.Add(Row("z", z));
    form.Add(Row("yaw", yaw));
    const std::weak_ptr<InteractionEditor> weak = weak_from_this();
    ae::ShowDialog("Anchor of " + roles[static_cast<std::size_t>(role)].id, form,
                   {{"Cancel", false, {}},
                    {"Apply", true, Guard(weak, [role, x, y, z, yaw](InteractionEditor& self) {
                         float v[4] = {};
                         const ae::Widget* fields[4] = {&x, &y, &z, &yaw};
                         for (int i = 0; i < 4; ++i) {
                             if (!ParseFloat(fields[i]->GetText(), v[i])) {
                                 self.SetStatus("Every anchor value needs a number.", true);
                                 return;
                             }
                         }
                         PlanarPose pose;
                         pose.position = Math::Vector3{v[0], v[1], v[2]};
                         pose.yaw = v[3];
                         self.Report(self.m_document.SetRoleAnchor(static_cast<std::size_t>(role), pose));
                     })}},
                   420.0F);
}

void InteractionEditor::ContactDialog(const int role, const int contact) {
    const auto& roles = m_document.Set().roles;
    if (role < 0 || role >= static_cast<int>(roles.size()) || contact >= static_cast<int>(roles[static_cast<std::size_t>(role)].contacts.size())) {
        return;
    }
    InteractionContact current;
    current.id = "hand";
    if (contact >= 0) {
        current = roles[static_cast<std::size_t>(role)].contacts[static_cast<std::size_t>(contact)];
    }
    const ae::Widget id = ae::TextInput(current.id, "Name of the contact");
    const ae::Widget x = ae::TextInput(FormatNumber(current.position.x), "0");
    const ae::Widget y = ae::TextInput(FormatNumber(current.position.y), "0");
    const ae::Widget z = ae::TextInput(FormatNumber(current.position.z), "0");
    ae::Widget form = ae::VBox(6.0);
    form.Padding(8.0);
    form.Add(Dim("A point on the character, in the frame of the clip's root (metres)."));
    form.Add(Row("Name", id));
    form.Add(Row("x", x));
    form.Add(Row("y", y));
    form.Add(Row("z", z));
    const std::weak_ptr<InteractionEditor> weak = weak_from_this();
    ae::ShowDialog(contact >= 0 ? "Edit Contact" : "Add Contact", form,
                   {{"Cancel", false, {}},
                    {"Apply", true, Guard(weak, [role, contact, id, x, y, z](InteractionEditor& self) {
                         InteractionContact value;
                         value.id = Trim(id.GetText());
                         float v[3] = {};
                         const ae::Widget* fields[3] = {&x, &y, &z};
                         for (int i = 0; i < 3; ++i) {
                             if (!ParseFloat(fields[i]->GetText(), v[i])) {
                                 self.SetStatus("The place of a contact needs three numbers.", true);
                                 return;
                             }
                         }
                         value.position = Math::Vector3{v[0], v[1], v[2]};
                         const std::size_t index = static_cast<std::size_t>(role);
                         self.Report(contact >= 0 ? self.m_document.SetContact(index, static_cast<std::size_t>(contact), value) : self.m_document.AddContact(index, value));
                     })}},
                   420.0F);
}

void InteractionEditor::LinkDialog(const int link) {
    const auto& links = m_document.Set().links;
    if (link >= static_cast<int>(links.size())) {
        return;
    }
    ContactLink current;
    current.fromRole = LeaderOf(m_document.Set()).id;
    if (link >= 0) {
        current = links[static_cast<std::size_t>(link)];
    }
    const ae::Widget fromRole = ae::TextInput(current.fromRole, "role");
    const ae::Widget fromContact = ae::TextInput(current.fromContact, "contact");
    const ae::Widget toRole = ae::TextInput(current.toRole, "role");
    const ae::Widget toContact = ae::TextInput(current.toContact, "contact");
    const ae::Widget weight = ae::TextInput(FormatNumber(current.weight), "1");
    ae::Widget form = ae::VBox(6.0);
    form.Padding(8.0);
    form.Add(Dim("Two contacts of two different roles that should meet. Weight says how much it matters when not all can."));
    form.Add(Row("From role", fromRole));
    form.Add(Row("From contact", fromContact));
    form.Add(Row("To role", toRole));
    form.Add(Row("To contact", toContact));
    form.Add(Row("Weight", weight));
    const std::weak_ptr<InteractionEditor> weak = weak_from_this();
    ae::ShowDialog(link >= 0 ? "Edit Link" : "Add Link", form,
                   {{"Cancel", false, {}},
                    {"Apply", true, Guard(weak, [link, fromRole, fromContact, toRole, toContact, weight](InteractionEditor& self) {
                         ContactLink value;
                         value.fromRole = Trim(fromRole.GetText());
                         value.fromContact = Trim(fromContact.GetText());
                         value.toRole = Trim(toRole.GetText());
                         value.toContact = Trim(toContact.GetText());
                         if (!ParseFloat(weight.GetText(), value.weight)) {
                             self.SetStatus("\"Weight\" is not a number.", true);
                             return;
                         }
                         self.Report(link >= 0 ? self.m_document.SetLink(static_cast<std::size_t>(link), value) : self.m_document.AddLink(value));
                     })}},
                   460.0F);
}

void InteractionEditor::ConditionDialog(const int condition) {
    const auto& start = m_document.Set().start;
    if (condition >= static_cast<int>(start.size())) {
        return;
    }
    TraversalCondition current;
    current.name = "partner.distance";
    current.hasMin = current.hasMax = true;
    current.min = 0.0;
    current.max = 2.0;
    if (condition >= 0) {
        current = start[static_cast<std::size_t>(condition)];
    }
    const ae::Widget number = ae::TextInput(current.name, "A number the set reads");
    const ae::Widget low = ae::TextInput(current.hasMin ? FormatNumber(current.min) : "", "empty: open");
    const ae::Widget high = ae::TextInput(current.hasMax ? FormatNumber(current.max) : "", "empty: open");
    ae::Widget form = ae::VBox(6.0);
    form.Padding(8.0);
    form.Add(Dim("Partner numbers: partner.distance, partner.height, partner.bearing, partner.facing, partner.angle, partner.turn."));
    form.Add(Dim("Any other name is a number of the graph (give it a value in the test strip)."));
    form.Add(Row("Number", number, "A partner number or a graph parameter"));
    form.Add(Row("From", low, "The lowest value that fits, included; empty for no lower limit"));
    form.Add(Row("To", high, "The highest value that fits, included; empty for no upper limit"));
    const std::weak_ptr<InteractionEditor> weak = weak_from_this();
    ae::ShowDialog(condition >= 0 ? "Edit Condition" : "Add Condition", form,
                   {{"Cancel", false, {}},
                    {"Apply", true, Guard(weak, [condition, number, low, high](InteractionEditor& self) {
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
                         self.Report(condition >= 0 ? self.m_document.SetStartCondition(static_cast<std::size_t>(condition), parsed)
                                                    : self.m_document.AddStartCondition(parsed));
                     })}},
                   520.0F);
}

void InteractionEditor::CorrectionDialog() {
    const CorrectionWindow& window = m_document.Set().correction;
    const ae::Widget from = ae::TextInput(FormatNumber(window.from), "0 to 1");
    const ae::Widget to = ae::TextInput(FormatNumber(window.to), "0 to 1");
    ae::Widget form = ae::VBox(6.0);
    form.Padding(8.0);
    form.Add(Dim("The part of the clip (0 to 1 of its length) over which the last offset between the anchors is worked off."));
    form.Add(Row("From", from));
    form.Add(Row("To", to));
    const std::weak_ptr<InteractionEditor> weak = weak_from_this();
    ae::ShowDialog("Correction Window", form,
                   {{"Cancel", false, {}},
                    {"Apply", true, Guard(weak, [from, to](InteractionEditor& self) {
                         float a = 0.0F;
                         float b = 0.0F;
                         if (!ParseFloat(from.GetText(), a) || !ParseFloat(to.GetText(), b)) {
                             self.SetStatus("The window needs two numbers.", true);
                             return;
                         }
                         self.Report(self.m_document.SetCorrection(a, b));
                     })}},
                   420.0F);
}

void InteractionEditor::AddDirectedVariantDialog() {
    const std::weak_ptr<InteractionEditor> weak = weak_from_this();
    const auto selected = m_document.SelectedVariant();
    AskText("Add Directed Variant", "Variant name", m_document.Set().id + "-directed", "Add Copy",
            [weak, selected](const std::string& id) {
                if (const auto self = weak.lock(); self && self->m_document.SelectedVariant() == selected) {
                    self->Report(self->m_document.AddDirectedVariant(id));
                }
            });
}

void InteractionEditor::DirectedSetupDialog() {
    const std::size_t selected = m_document.SelectedVariant();
    const auto& directed = m_document.Variants().variants[selected].directed;
    if (!directed) {
        return;
    }
    std::vector<std::string> roles;
    for (const auto& role : m_document.Set().roles) {
        roles.push_back(role.id);
    }
    const auto indexOf = [&roles](const std::string& id) {
        return static_cast<int>(std::ranges::find(roles, id) - roles.begin());
    };
    const ae::Widget initiator = ae::Combo(roles, indexOf(directed->initiator));
    const ae::Widget recipient = ae::Combo(roles, indexOf(directed->recipient));
    const ae::Widget anchor = ae::Combo({"Between the roles", "Initiator", "Recipient"}, static_cast<int>(directed->anchor));
    const float originalDistance = directed->approachDistanceTolerance;
    const float originalAngle = directed->approachAngleTolerance;
    const std::string shownDistance = FormatNumber(originalDistance);
    const std::string shownAngle = FormatNumber(originalAngle);
    const ae::Widget distance = ae::TextInput(shownDistance, "metres");
    const ae::Widget angle = ae::TextInput(shownAngle, "radians");
    ae::Widget form = ae::VBox(6.0);
    form.Padding(8.0);
    form.Add(Row("Initiator", initiator));
    form.Add(Row("Recipient", recipient));
    form.Add(Row("Placement anchor", anchor));
    form.Add(Row("Distance (m)", distance, "Approach distance tolerance"));
    form.Add(Row("Angle (rad)", angle, "Approach angle tolerance"));
    const std::weak_ptr<InteractionEditor> weak = weak_from_this();
    ae::ShowDialog("Directed Setup", form,
                   {{"Cancel", false, {}},
                    {"Apply", true, Guard(weak, [selected, roles = std::move(roles), initiator, recipient, anchor, distance, angle,
                                                       originalDistance, originalAngle, shownDistance, shownAngle](InteractionEditor& self) {
                         if (self.m_document.SelectedVariant() != selected) {
                             return;
                         }
                         const int a = initiator.SelectedIndex();
                         const int b = recipient.SelectedIndex();
                         const int location = anchor.SelectedIndex();
                         const std::string enteredDistance = distance.GetText();
                         const std::string enteredAngle = angle.GetText();
                         float metres = originalDistance;
                         float radians = originalAngle;
                         if (a < 0 || b < 0 || static_cast<std::size_t>(a) >= roles.size() ||
                             static_cast<std::size_t>(b) >= roles.size() || location < 0 || location > 2 ||
                             (enteredDistance != shownDistance && !ParseFloat(enteredDistance, metres)) ||
                             (enteredAngle != shownAngle && !ParseFloat(enteredAngle, radians))) {
                             self.SetStatus("Choose two roles and enter numeric tolerances.", true);
                             return;
                         }
                         self.Report(self.m_document.SetDirectedApproach(roles[static_cast<std::size_t>(a)],
                             roles[static_cast<std::size_t>(b)], static_cast<InteractionAnchor>(location), metres, radians));
                     })}},
                   520.0F);
}

void InteractionEditor::ShowDirectedExitsMenu() {
    const auto& directed = m_document.Variants().variants[m_document.SelectedVariant()].directed;
    if (!directed) {
        return;
    }
    std::vector<ae::MenuItem> items;
    const std::weak_ptr<InteractionEditor> weak = weak_from_this();
    for (const auto phase : {DirectedExitPhase::Completed, DirectedExitPhase::Interrupted}) {
        for (const auto participant : {DirectedParticipant::Initiator, DirectedParticipant::Recipient}) {
            const bool initiator = participant == DirectedParticipant::Initiator;
            const std::string role = initiator ? directed->initiator : directed->recipient;
            const std::string when = phase == DirectedExitPhase::Completed ? "On completion" : "On interruption";
            items.push_back(ae::MenuItem::Item(when + ": " + role, Guard(weak, [phase, participant](InteractionEditor& self) {
                self.DirectedExitDialog(phase, participant);
            })));
        }
    }
    ae::ShowSearchMenu(items, m_directedExitsButton, "Find a directed exit");
}

void InteractionEditor::DirectedExitDialog(const DirectedExitPhase phase, const DirectedParticipant participant) {
    const std::size_t selected = m_document.SelectedVariant();
    const auto& directed = m_document.Variants().variants[selected].directed;
    if (!directed) {
        return;
    }
    const bool completed = phase == DirectedExitPhase::Completed;
    const bool initiator = participant == DirectedParticipant::Initiator;
    const auto& exits = completed ? directed->completed : directed->interrupted;
    const InteractionExit current = initiator ? exits.initiator : exits.recipient;
    const auto role = initiator ? directed->initiator : directed->recipient;

    const ae::Widget kind = ae::Combo({"Release to graph", "Ragdoll", "Follow-up clip"}, static_cast<int>(current.kind));
    const ae::Widget clip = ae::TextInput(current.clip, "Clip name");
    const ae::Widget blend = ae::TextInput(FormatNumber(current.blendSeconds), "seconds");
    const ae::Widget right = ae::TextInput(FormatNumber(current.impulse.x), "m/s");
    const ae::Widget up = ae::TextInput(FormatNumber(current.impulse.y), "m/s");
    const ae::Widget forward = ae::TextInput(FormatNumber(current.impulse.z), "m/s");
    ae::Widget form = ae::VBox(6.0);
    form.Padding(8.0);
    form.Add(Row("Action", kind));
    form.Add(Row("Follow-up clip", clip, "Used only by Follow-up clip"));
    form.Add(Row("Blend (seconds)", blend, "0 to 10 seconds"));
    form.Add(Dim("Ragdoll only: initial velocity in the role's local frame."));
    form.Add(Row("Right (m/s)", right));
    form.Add(Row("Up (m/s)", up));
    form.Add(Row("Forward (m/s)", forward));

    const std::weak_ptr<InteractionEditor> weak = weak_from_this();
    ae::ShowDialog((completed ? "On Completion: " : "On Interruption: ") + role, form,
                   {{"Cancel", false, {}},
                    {"Apply", true, Guard(weak, [selected, phase, participant, current, kind, clip, blend, right, up, forward](InteractionEditor& self) {
                         if (self.m_document.SelectedVariant() != selected) {
                             return;
                         }
                         const int action = kind.SelectedIndex();
                         if (action < 0 || action > 2) {
                             self.SetStatus("Choose an exit action.", true);
                             return;
                         }
                         const auto read = [](const ae::Widget& input, const float original, float& result) {
                             const std::string text = input.GetText();
                             // Formatting the initial value is for display; an untouched field retains its full precision.
                             if (text == FormatNumber(original)) {
                                 result = original;
                                 return true;
                             }
                             return ParseFloat(text, result);
                         };
                         InteractionExit value;
                         value.kind = static_cast<InteractionExitKind>(action);
                         if (!read(blend, current.blendSeconds, value.blendSeconds)) {
                             self.SetStatus("Enter a numeric blend duration.", true);
                             return;
                         }
                         if (value.kind == InteractionExitKind::Clip) {
                             value.clip = Trim(clip.GetText());
                         } else if (value.kind == InteractionExitKind::Ragdoll &&
                                    (!read(right, current.impulse.x, value.impulse.x) ||
                                     !read(up, current.impulse.y, value.impulse.y) ||
                                     !read(forward, current.impulse.z, value.impulse.z))) {
                             self.SetStatus("Enter three numeric velocity values.", true);
                             return;
                         }
                         self.Report(self.m_document.SetDirectedExit(phase, participant, value));
                     })}},
                   500.0F);
}

// ------------------------------------------------------------------------------------------------ preview

void InteractionEditor::PlacePartner() {
    m_partner = m_testSetup.PartnerPose();
    char text[32];
    if (m_distanceLabel) {
        std::snprintf(text, sizeof(text), "%.2f m", m_testSetup.distance);
        m_distanceLabel.Text(text);
    }
    if (m_bearingLabel) {
        std::snprintf(text, sizeof(text), "%.2f rad", m_testSetup.bearing);
        m_bearingLabel.Text(text);
    }
    if (m_facingLabel) {
        std::snprintf(text, sizeof(text), "%.2f rad", m_testSetup.facing);
        m_facingLabel.Text(text);
    }
}

void InteractionEditor::RebuildClipRows() {
    const std::weak_ptr<InteractionEditor> weak = weak_from_this();
    m_clipRows.Clear();
    m_clipCombos.clear();
    const std::vector<std::string> clips = LibraryClips();
    std::vector<std::string> items{clips.empty() ? "(no library chosen)" : "(choose a clip)"};
    items.insert(items.end(), clips.begin(), clips.end());
    const auto& roles = m_document.Set().roles;
    for (std::size_t r = 0U; r < roles.size(); ++r) {
        ae::Widget combo = ae::Combo(items, 0);
        combo.Enabled(!clips.empty());
        combo.OnChanged(Guard(weak, [r](InteractionEditor& self, const ae::Event& event) {
            const std::vector<std::string> names = self.LibraryClips();
            const int index = event.row - 1;
            if (index < 0 || index >= static_cast<int>(names.size())) {
                return;
            }
            self.Report(self.m_document.SetRoleClip(r, names[static_cast<std::size_t>(index)]));
        }));
        m_clipCombos.push_back(combo);
        m_clipRows.Add(InspectorField(roles[r].id + " clip", combo, "The clip this role plays"));
    }
}

void InteractionEditor::LoadPreviewClips() {
    for (auto& clip : m_previewClips) {
        clip.reset();
    }
    if (m_checkAgainst.empty()) {
        return;
    }
    const std::vector<ClipName> names = ReadLibraryClipNames(m_checkAgainst);
    const auto& roles = m_document.Set().roles;
    for (std::size_t r = 0U; r < roles.size() && r < kMaximumPreviewRoles; ++r) {
        const auto found = std::ranges::find_if(names, [&](const ClipName& n) { return n.name == roles[r].clip; });
        if (found == names.end()) {
            continue;
        }
        const std::string path = ae::ResolveGuid(found->clip);
        std::shared_ptr<const PoseClip> clip = path.empty() ? nullptr : LoadPoseClip(path);
        if (clip != nullptr && clip->Skeletal()) {
            m_previewClips[r] = std::move(clip);
        }
    }
}

std::vector<AeViewBone> InteractionEditor::PreviewBones() {
    std::vector<AeViewBone> bones;
    // Where the two stand now: a cross and an arrow for the facing, in dark colours.
    AddCross(bones, m_testSetup.leader.position, 0.12F, 0.55F, 0.28F, 0.20F);
    AddFacing(bones, m_testSetup.leader, 0.55F, 0.28F, 0.20F);
    AddCross(bones, m_partner.position, 0.12F, 0.20F, 0.35F, 0.55F);
    AddFacing(bones, m_partner, 0.20F, 0.35F, 0.55F);
    const InteractionSet& set = m_document.Set();
    std::shared_ptr<const PairGroup> matched;
    if (m_previewMatched || set.roles.size() != 2U) {
        std::vector<GroupMember> members;
        for (std::size_t r = 0U; r < set.roles.size(); ++r) {
            const double duration = r < kMaximumPreviewRoles && m_previewClips[r] ? m_previewClips[r]->Duration() : 1.0;
            members.push_back(GroupMember{set.roles[r].id, "c" + std::to_string(r), duration > 0.0 ? duration : 1.0});
        }
        matched = PairGroup::Start(std::make_shared<const InteractionSet>(set), std::move(members),
                                   AnchorBetween(m_testSetup.leader, m_partner), 0.0).group;
        if (!matched) {
            return bones;
        }
        AddCross(bones, matched->WorldAnchor().position, 0.2F, 0.9F, 0.9F, 0.9F);
    }
    for (std::size_t r = 0U; r < set.roles.size() && r < kMaximumPreviewRoles; ++r) {
        const float* colour = kRoleColours[r];
        const std::string& role = set.roles[r].id;
        const PlanarPose base = matched ? matched->BasePlacement(role)
                                       : InteractionTestPreviewPose(set, role, m_testSetup.leader, m_partner).value_or(PlanarPose{});
        AddCross(bones, base.position, 0.1F, colour[0], colour[1], colour[2]);
        AddFacing(bones, base, colour[0], colour[1], colour[2]);
        if (!m_previewClips[r]) {
            continue;
        }
        const PlanarPose place = matched ? matched->Placement(role, m_time) : base;
        const std::vector<Api::PosedJoint> pose = Api::SamplePose(*m_previewClips[r], m_time, false);
        if (pose.empty()) {
            continue;
        }
        float originX = 0.0F;
        float originZ = 0.0F;
        for (const Api::PosedJoint& joint : Api::SamplePose(*m_previewClips[r], 0.0, false)) {
            if (joint.parent < 0) {
                originX = joint.x;
                originZ = joint.z;
                break;
            }
        }
        const auto world = [&](const Api::PosedJoint& joint) {
            return TransformPoint(place, Math::Vector3{joint.x - originX, joint.y, joint.z - originZ});
        };
        for (const Api::PosedJoint& joint : pose) {
            if (joint.parent < 0 || static_cast<std::size_t>(joint.parent) >= pose.size()) {
                continue;
            }
            AddLine(bones, world(pose[static_cast<std::size_t>(joint.parent)]), world(joint), colour[0], colour[1], colour[2]);
        }
    }
    return bones;
}

void InteractionEditor::TickPreview() {
    if (!m_view) {
        return;
    }
    const auto& roles = m_document.Set().roles;
    // What the clips depend on: the roles, their clip names and the library. A change loads them again.
    std::string key = m_checkAgainst;
    std::string roleKey = m_checkAgainst;
    for (const InteractionRole& role : roles) {
        key += "|" + role.id + ":" + role.clip;
        roleKey += "|" + role.id;
    }
    if (roleKey != m_roleKey) {
        m_roleKey = roleKey;
        RebuildClipRows();
        m_previewKey.clear();
    }
    if (key != m_previewKey) {
        m_previewKey = key;
        m_time = 0.0;
        LoadPreviewClips();
        m_previewTicks = 0;
        const std::vector<std::string> clips = LibraryClips();
        for (std::size_t r = 0U; r < roles.size() && r < m_clipCombos.size(); ++r) {
            const auto found = std::ranges::find(clips, roles[r].clip);
            m_clipCombos[r].Selected(found == clips.end() ? 0 : static_cast<int>(found - clips.begin()) + 1);
        }
        std::string note;
        if (m_checkAgainst.empty()) {
            note = m_libraries.empty() ? "Create an Animation Library with + Add > Animation."
                                       : "Choose a library to preview clips.";
        } else if (clips.empty()) {
            note = "The selected library has no clips.";
        } else {
            note = "Crosses mark each role's start.";
        }
        m_previewNote.Text(note).Tooltip(note);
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
    if (m_previewTicks == 3) {
        FramePreview();
    }
    ++m_previewTicks;
    m_view.SetBones(PreviewBones());
}

void InteractionEditor::FramePreview() {
    if (m_view) {
        const float cx = (m_testSetup.leader.position.x + m_partner.position.x) * 0.5F;
        const float cz = (m_testSetup.leader.position.z + m_partner.position.z) * 0.5F;
        const float span = std::max(2.0F, std::hypot(m_testSetup.leader.position.x - m_partner.position.x,
                                                    m_testSetup.leader.position.z - m_partner.position.z));
        m_view.Frame(cx, 0.5F, cz, std::max(1.2F, span * 0.75F));
    }
}

// ------------------------------------------------------------------------------------------------ the project

std::vector<std::string> InteractionEditor::ProjectLibraries() const {
    std::vector<std::string> paths;
    for (const ae::ProjectFile& file : ae::ListAssets(AE_ASSET_KIND_ANIMATION_LIBRARY)) {
        paths.push_back(file.path);
    }
    std::ranges::sort(paths);
    return paths;
}

std::vector<std::string> InteractionEditor::LibraryClips() const {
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

bool InteractionEditor::HasInvalidTestInput() const noexcept {
    return std::ranges::any_of(m_invalidLeaderFields, [](const bool invalid) { return invalid; }) ||
           !m_invalidGraphNumbers.empty();
}

void InteractionEditor::Save() {
    if (HasInvalidTestInput()) {
        SetStatus("Enter valid numbers in Details > Test before saving.", true);
        return;
    }
    const bool savedAsset = m_document.IsDirty();
    if (savedAsset) {
        const DocumentResult result = m_document.Save();
        if (!result.IsOk()) {
            SetStatus(result.message, true);
            return;
        }
        // The graph palette and bindings may already have the v1 or earlier v2 version cached.
        static_cast<void>(LoadProjectDatabases());
        Changed();
    }
    if (m_testSetup != m_savedTestSetup) {
        if (m_testSetupPath.empty()) {
            m_testSetupPath = FindTestSetupPath(PathFromUtf8(m_path));
        }
        if (!SaveInteractionTestSetup(m_testSetupPath, m_testSetup)) {
            SetStatus(savedAsset ? "Interaction saved, but the test setup could not be written to project data."
                                 : "Could not write the test setup to project data.", true);
            return;
        }
        m_savedTestSetup = m_testSetup;
        m_testStale = true;
        SetStatus(savedAsset ? "Interaction and test setup saved." : "Test setup saved.");
        return;
    }
    SetStatus(savedAsset ? "Interaction saved." : "Already saved.");
}

void InteractionEditor::RequestClose(std::function<void()> onClosed) {
    if (m_closeAsked) {
        return;
    }
    if (!Dirty()) {
        onClosed();
        return;
    }
    m_closeAsked = true;
    m_onClosed = std::move(onClosed);
    const std::weak_ptr<InteractionEditor> weak = weak_from_this();
    ae::Widget content = ae::Label("This interaction has unsaved changes.");
    content.Padding(8.0);
    std::vector<ae::DialogButton> buttons;
    buttons.push_back({"Cancel", false, Guard(weak, [](InteractionEditor& self) { self.m_closeAsked = false; })});
    buttons.push_back({"Don't Save", false, Guard(weak, [](InteractionEditor& self) {
                           self.m_closeAsked = false;
                           if (self.m_onClosed) {
                               self.m_onClosed();
                           }
                       })});
    buttons.push_back({"Save", true, Guard(weak, [](InteractionEditor& self) {
                           self.m_closeAsked = false;
                           self.Save();
                           if (!self.Dirty() && self.m_onClosed) {
                               self.m_onClosed();
                           }
                       })});
    ae::ShowDialog("Close Interaction", content, std::move(buttons), 420.0F);
}

} // namespace AE::PoseDrive
