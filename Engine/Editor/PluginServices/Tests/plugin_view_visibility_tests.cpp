// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "../Internal/plugin_view_visibility.h"

#include <gtest/gtest.h>

namespace AE::PluginServices::Tests {
namespace {

TEST(PluginViewVisibility, SkipsInactiveStackPagesEvenWithAValidStaleRectangle) {
    auto pages = prism::make<prism::StackSwitcher>();
    auto first = prism::make<prism::Widget>();
    auto firstView = prism::make<prism::Widget>();
    auto second = prism::make<prism::Widget>();
    auto secondView = prism::make<prism::Widget>();
    first->addChild(firstView);
    second->addChild(secondView);
    pages->addPage(first).addPage(second);
    firstView->arrange({4, 4, 300, 180});
    EXPECT_TRUE(IsPluginViewVisible(*firstView, pages.get()));
    EXPECT_FALSE(IsPluginViewVisible(*secondView, pages.get()));
    pages->setActiveIndex(1);
    ASSERT_GE(firstView->rect().w, 300);
    EXPECT_FALSE(IsPluginViewVisible(*firstView, pages.get()));
    EXPECT_TRUE(IsPluginViewVisible(*secondView, pages.get()));
}

TEST(PluginViewVisibility, RejectsHiddenAncestorsAndMismatchedRoots) {
    auto outer = prism::make<prism::Widget>();
    auto root = prism::make<prism::Widget>();
    auto view = prism::make<prism::Widget>();
    auto other = prism::make<prism::Widget>();
    root->addChild(view);
    outer->addChild(root);
    EXPECT_TRUE(IsPluginViewVisible(*view, root.get()));
    EXPECT_TRUE(IsPluginViewVisible(*view, nullptr));
    EXPECT_FALSE(IsPluginViewVisible(*view, other.get()));
    outer->setVisible(false);
    EXPECT_FALSE(IsPluginViewVisible(*view, root.get()));
    outer->setVisible(true);
    view->setVisible(false);
    EXPECT_FALSE(IsPluginViewVisible(*view, root.get()));
}

TEST(PluginViewVisibility, SkipsCollapsedExpanderContent) {
    auto expander = prism::make<prism::Expander>("Preview", false);
    auto view = prism::make<prism::Widget>();
    expander->setContent(view);
    EXPECT_FALSE(IsPluginViewVisible(*view, expander.get()));
    expander->setExpanded(true);
    EXPECT_TRUE(IsPluginViewVisible(*view, expander.get()));
}

} // namespace
} // namespace AE::PluginServices::Tests
