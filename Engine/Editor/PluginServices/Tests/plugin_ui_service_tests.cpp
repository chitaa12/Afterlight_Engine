// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "native_plugin_host.h"
#include "plugin_services_editor.h"
#include "prism/Application.h"
#include "prism/Containers.h"
#include "prism/Controls.h"
#include "prism/TableView.h"
#include "prism/TextInput.h"

#include <algorithm>
#include <filesystem>
#include <string>
#include <vector>

#include <gtest/gtest.h>

namespace AE::PluginServices::Tests {
namespace {

const std::filesystem::path kUiPluginPath{AE_TEST_PLUGIN_UI_PATH};

struct ReportService final {
    AeServiceHeader header{sizeof(ReportService), 1U};
    void (*note)(const char* what) = nullptr;
};

std::vector<std::string>& Notes() {
    static std::vector<std::string> notes;
    return notes;
}

ReportService& Report() {
    static ReportService report{{sizeof(ReportService), 1U}, [](const char* what) { Notes().emplace_back(what); }};
    return report;
}

bool Noted(const std::string& line) {
    return std::ranges::find(Notes(), line) != Notes().end();
}

AeWidget RootHandle() {
    for (const std::string& note : Notes()) {
        if (note.rfind("root=", 0U) == 0U) {
            return std::stoull(note.substr(5U));
        }
    }
    return 0U;
}

template <class T>
T* Child(prism::Widget& parent, const std::size_t index) {
    return index < parent.children().size() ? dynamic_cast<T*>(parent.children()[index].get()) : nullptr;
}

TEST(PluginUiService, APluginBuildsAPanelOutOfEditorWidgetsAndHearsTheirEvents) {
    Notes().clear();
    Plugins::PluginServiceRegistry services;
    ASSERT_TRUE(services.Register("ae.report.v1", &Report()));
    ASSERT_TRUE(RegisterEditorPluginServices(services));
    Plugins::NativePluginRegistry registry;
    Plugins::NativePluginHost host(registry, &services);
    const Plugins::NativePluginLoadResult loaded = host.Load(kUiPluginPath);
    ASSERT_TRUE(loaded.IsLoaded()) << loaded.message;

    EXPECT_TRUE(Noted("unknown kind: ok"));
    EXPECT_TRUE(Noted("bad icon: refused"));
    EXPECT_TRUE(Noted("click on a label: refused"));
    EXPECT_TRUE(Noted("columns: ok"));
    EXPECT_TRUE(Noted("columns again: refused")) << "a table's columns are set once";
    EXPECT_TRUE(Noted("add label: ok"));
    EXPECT_TRUE(Noted("a box in itself: refused"));
    EXPECT_TRUE(Noted("a label in a label: refused"));
    // A menu needs an application to show in; another test of the run may have left one.
    EXPECT_EQ(Noted("menu without an application: refused"), !prism::Application::exists());

    const prism::Ref<prism::Widget> root = WidgetOfHandle(RootHandle());
    ASSERT_NE(root, nullptr);
    ASSERT_EQ(root->children().size(), 8U);
    EXPECT_TRUE(Noted("timeline tracks: ok"));
    EXPECT_TRUE(Noted("bad timeline track: refused"));
    EXPECT_TRUE(Noted("bad timeline time: refused"));
    EXPECT_TRUE(Noted("timeline hierarchy: ok"));
    EXPECT_TRUE(Noted("bad hierarchy parent: refused"));
    EXPECT_TRUE(Noted("duplicate hierarchy id: refused"));

    auto* label = Child<prism::Label>(*root, 0U);
    auto* button = Child<prism::Button>(*root, 1U);
    auto* input = Child<prism::TextInput>(*root, 2U);
    auto* combo = Child<prism::ComboBox>(*root, 3U);
    auto* slider = Child<prism::Slider>(*root, 4U);
    auto* table = Child<prism::TableView>(*root, 5U);
    ASSERT_NE(label, nullptr);
    ASSERT_NE(button, nullptr);
    ASSERT_NE(input, nullptr);
    ASSERT_NE(combo, nullptr);
    ASSERT_NE(slider, nullptr);
    ASSERT_NE(table, nullptr);

    EXPECT_EQ(label->text(), "Hello") << "the plugin let go of its handle; the widget stays in its parent";
    EXPECT_EQ(button->text(), "Go");
    EXPECT_EQ(slider->min(), 10.0F);
    EXPECT_EQ(slider->max(), 20.0F);
    EXPECT_EQ(slider->value(), 15.0F);
    EXPECT_EQ(table->columnCount(), 2);
    EXPECT_EQ(table->rowCount(), 3);
    ASSERT_TRUE(table->cellText);
    EXPECT_EQ(table->cellText(2, 1), "r2c1");

    Notes().clear();
    button->onClick();
    input->onCommit("typed");
    combo->setSelected(2, true);
    table->onActivate(1);
    EXPECT_EQ(Notes(), (std::vector<std::string>{"event 1 row=-1 value=0 text=", "event 3 row=-1 value=0 text=typed",
                                                  "event 2 row=2 value=0 text=", "event 5 row=1 value=0 text="}));

    auto* timeline = Child<prism::Slider>(*root, 6U);
    ASSERT_NE(timeline, nullptr);
    timeline->arrange({0.0F, 0.0F, 400.0F, 80.0F});
    Notes().clear();
    EXPECT_FALSE(timeline->onMouseDown({{30.0F, 32.0F}, prism::MouseButton::Left}));
    EXPECT_TRUE(Notes().empty()) << "the track headers are not part of the time axis";
    EXPECT_TRUE(timeline->onMouseDown({{276.0F, 32.0F}, prism::MouseButton::Left}));
    EXPECT_FLOAT_EQ(timeline->value(), 0.5F);
    EXPECT_TRUE(timeline->onMouseMove({{420.0F, 32.0F}, prism::MouseButton::None}));
    EXPECT_TRUE(timeline->onMouseUp({{420.0F, 32.0F}, prism::MouseButton::Left}));
    EXPECT_EQ(Notes(), (std::vector<std::string>{"event 2 row=-1 value=0.5 text=", "event 2 row=-1 value=1 text=",
                                                  "event 3 row=-1 value=1 text="}));

    auto* tree = Child<prism::Slider>(*root, 7U);
    ASSERT_NE(tree, nullptr);
    const auto expanded = tree->measure({500.0F, 200.0F});
    const float row = expanded.y * 0.25F; // ruler, actor, graph, clip
    tree->arrange({0.0F, 0.0F, 500.0F, expanded.y});
    Notes().clear();
    EXPECT_TRUE(tree->onMouseDown({{12.0F, row * 1.5F}, prism::MouseButton::Left}));
    EXPECT_FLOAT_EQ(tree->measure({500.0F, 200.0F}).y, row * 2.0F) << "collapse survives refreshing the capture data";
    EXPECT_FALSE(tree->onMouseDown({{40.0F, row * 3.5F}, prism::MouseButton::Left})) << "collapsed rows do not hit-test";
    EXPECT_TRUE(tree->onMouseDown({{12.0F, row * 1.5F}, prism::MouseButton::Left}));
    EXPECT_FLOAT_EQ(tree->measure({500.0F, 200.0F}).y, expanded.y);
    EXPECT_TRUE(tree->onMouseDown({{60.0F, row * 3.5F}, prism::MouseButton::Left}));
    EXPECT_FLOAT_EQ(tree->value(), 0.0F) << "clicking a tree row does not move the playhead";
    EXPECT_EQ(Notes(), (std::vector<std::string>{"event 4 row=0 value=0 text=actor", "event 4 row=0 value=0 text=actor",
                                                  "event 4 row=2 value=0 text=clip"}));

    // After the plugin unloads its widgets (kept alive here) answer nothing and its handles are gone.
    const AeWidget handle = RootHandle();
    Notes().clear();
    EXPECT_TRUE(host.Unload("ae.test-ui"));
    EXPECT_EQ(WidgetOfHandle(handle), nullptr);
    Notes().clear();
    button->onClick();
    table->onActivate(0);
    timeline->onMouseDown({{180.0F, 32.0F}, prism::MouseButton::Left});
    EXPECT_EQ(table->cellText(0, 0), "");
    EXPECT_TRUE(Notes().empty()) << "no call into the unloaded library";
    UnregisterEditorPluginServices(services);
}

TEST(PluginUiService, APluginWrittenWithTheCppWrapperWorksAndLeavesNothingBehind) {
    Notes().clear();
    Plugins::PluginServiceRegistry services;
    ASSERT_TRUE(services.Register("ae.report.v1", &Report()));
    ASSERT_TRUE(RegisterEditorPluginServices(services));
    Plugins::NativePluginRegistry registry;
    Plugins::NativePluginHost host(registry, &services);
    const Plugins::NativePluginLoadResult loaded = host.Load(std::filesystem::path{AE_TEST_PLUGIN_CPP_PATH});
    ASSERT_TRUE(loaded.IsLoaded()) << loaded.message;

    const prism::Ref<prism::Widget> root = WidgetOfHandle(RootHandle());
    ASSERT_NE(root, nullptr);
    ASSERT_EQ(root->children().size(), 3U);
    auto* input = Child<prism::TextInput>(*root, 0U);
    auto* button = Child<prism::Button>(*root, 1U);
    auto* table = Child<prism::TableView>(*root, 2U);
    ASSERT_NE(input, nullptr);
    ASSERT_NE(button, nullptr);
    ASSERT_NE(table, nullptr);
    EXPECT_EQ(button->text(), "Go");
    EXPECT_EQ(table->rowCount(), 3);
    EXPECT_EQ(table->cellText(1, 0), "r1c0");
    EXPECT_FALSE(table->column(0).sortable) << "a plugin can keep the order it gives";
    Notes().clear();
    table->onCellClick(2, 0, prism::Vec2{7.0F, 9.0F});
    EXPECT_EQ(Notes(), (std::vector<std::string>{"cell 2,0 at 7"}));

    Notes().clear();
    button->onClick();
    input->onCommit("zed");
    EXPECT_EQ(Notes(), (std::vector<std::string>{"clicked", "commit zed"}));

    Notes().clear();
    EXPECT_TRUE(host.Unload("ae.test-cpp"));
    Notes().clear();
    button->onClick();
    EXPECT_TRUE(Notes().empty());
    UnregisterEditorPluginServices(services);
}

TEST(PluginUiService, AWidgetCannotBeMadeWithoutTheCapability) {
    Plugins::PluginServiceRegistry services;
    ASSERT_TRUE(RegisterEditorPluginServices(services));
    const Plugins::PluginServiceEntry entry = services.Find(AE_SERVICE_UI);
    ASSERT_NE(entry.table, nullptr);
    EXPECT_EQ(entry.requiredCapability, AE_CAPABILITY_EDITOR_UI);
    const auto* table = static_cast<const AeUiService*>(entry.table);
    EXPECT_EQ(table->create(nullptr, AE_WIDGET_LABEL), 0U) << "a call that is not from a plugin's host table";
}

} // namespace
} // namespace AE::PluginServices::Tests
