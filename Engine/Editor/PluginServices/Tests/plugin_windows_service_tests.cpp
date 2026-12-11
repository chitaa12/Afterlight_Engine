// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "../Internal/plugin_services_internal.h"
#include "native_plugin_host.h"
#include "plugin_services_editor.h"
#include "prism/Controls.h"
#include "prism/Menu.h"

#include <algorithm>
#include <filesystem>
#include <string>
#include <vector>

#include <gtest/gtest.h>

namespace AE::PluginServices::Tests {
namespace {

const std::filesystem::path kWindowsPluginPath{AE_TEST_PLUGIN_WINDOWS_PATH};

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

TEST(PluginWindowsService, APluginOpensEntityTabsAndMenuEntriesAndTheyGoWithIt) {
    Notes().clear();
    Plugins::PluginServiceRegistry services;
    ASSERT_TRUE(services.Register("ae.report.v1", &Report()));
    ASSERT_TRUE(RegisterEditorPluginServices(services));
    Plugins::NativePluginRegistry registry;
    Plugins::NativePluginHost host(registry, &services);
    const Plugins::NativePluginLoadResult loaded = host.Load(kWindowsPluginPath);
    ASSERT_TRUE(loaded.IsLoaded()) << loaded.message;

    EXPECT_TRUE(Noted("no body: refused"));
    EXPECT_TRUE(Noted("sessions: ok"));
    EXPECT_TRUE(Noted("sessions again: busy"));
    EXPECT_TRUE(Noted("menu: ok"));
    EXPECT_EQ(prism::MenuExtensions::global().topLevelMenus(), (std::vector<std::string>{"Tools"}));

    // An Entity Editor opens: the plugin hears of it, sets its slot and adds a tab (twice with one id: one tab).
    Notes().clear();
    const auto session = MakePluginEntitySession("ae.test-windows", "/p/a.aeentity", nullptr);
    ASSERT_NE(session, nullptr);
    EXPECT_TRUE(Noted("entity opened /p/a.aeentity"));
    EXPECT_TRUE(Noted("same id, same tab"));
    auto* slot = dynamic_cast<prism::Button*>(session->SlotWidget().get());
    ASSERT_NE(slot, nullptr);
    EXPECT_EQ(slot->text(), "Slot");
    const auto tabs = session->Workspaces();
    ASSERT_EQ(tabs.size(), 1U);
    EXPECT_EQ(tabs[0]->Id(), "tab-1");
    EXPECT_EQ(tabs[0]->Name(), "Fixture Tab");
    EXPECT_TRUE(tabs[0]->Dirty());
    EXPECT_NE(tabs[0]->Root(), nullptr);
    EXPECT_EQ(session->TakeActivation(), tabs[0]);
    EXPECT_EQ(session->TakeActivation(), nullptr);

    Notes().clear();
    tabs[0]->Update(1, true);
    tabs[0]->Save();
    EXPECT_EQ(Notes(), (std::vector<std::string>{"workspace frame shown", "workspace save"}));
    tabs[0]->RequestClose();
    EXPECT_TRUE(tabs[0]->Closed()) << "no close callback: the tab closes";
    EXPECT_TRUE(session->Workspaces().empty());

    EXPECT_EQ(MakePluginEntitySession("ae.other", "/p/a.aeentity", nullptr), nullptr);

    Notes().clear();
    host.UnloadAll();
    EXPECT_EQ(MakePluginEntitySession("ae.test-windows", "/p/b.aeentity", nullptr), nullptr) << "gone with the plugin";
    EXPECT_TRUE(tabs[0]->Closed());
    EXPECT_FALSE(Noted("entity closed")) << "the unloaded plugin is not called again";
    EXPECT_EQ(prism::MenuExtensions::global().size(), 0U) << "the menu entry goes with the plugin";
    UnregisterEditorPluginServices(services);
}

TEST(PluginViewportService, IsRegisteredWithItsCapabilityAndMakesNoViewWithoutAnEditor) {
    BindEditor(nullptr);
    Plugins::PluginServiceRegistry services;
    ASSERT_TRUE(RegisterEditorPluginServices(services));
    const Plugins::PluginServiceEntry entry = services.Find(AE_SERVICE_VIEWPORT);
    ASSERT_NE(entry.table, nullptr);
    EXPECT_EQ(entry.requiredCapability, AE_CAPABILITY_EDITOR_VIEWPORT);
    const auto* table = static_cast<const AeViewportService*>(entry.table);
    EXPECT_EQ(table->createView(nullptr), 0U) << "not a plugin's host table";
    EXPECT_EQ(table->header.version, 4U);
    EXPECT_EQ(table->header.structSize, sizeof(AeViewportService));
    ASSERT_NE(table->setReplayTrajectories, nullptr);
    EXPECT_EQ(table->setReplayTrajectories(nullptr, 0U, nullptr, 0U, 0), AE_ERR_NOT_FOUND);
    ASSERT_NE(table->setLines, nullptr);
    EXPECT_EQ(table->setLines(nullptr, 0U, nullptr, 0U), AE_ERR_NOT_FOUND);
    ASSERT_NE(table->startReplay, nullptr);
    EXPECT_EQ(table->startReplay(nullptr, 0U, 0U, 0U, nullptr, nullptr), AE_ERR_NOT_FOUND);
    EXPECT_EQ(table->stopReplay(nullptr, 0U), AE_ERR_NOT_FOUND);
    AeViewportReplayInfo replay{};
    EXPECT_EQ(table->showReplay(nullptr, 0U, 0U, &replay), AE_ERR_NOT_FOUND);
    UnregisterEditorPluginServices(services);
}

} // namespace
} // namespace AE::PluginServices::Tests
