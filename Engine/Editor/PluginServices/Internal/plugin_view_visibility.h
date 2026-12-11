// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include "prism/Layouts.h"

namespace AE::PluginServices {

// The view image is composed separately from Prism paint. A hidden layout branch
// may still hold the rectangle from when it was visible, so the rect is not enough.
[[nodiscard]] inline bool IsPluginViewVisible(const prism::Widget& view, const prism::Widget* root) {
    bool belongsToRoot = root == nullptr;
    const prism::Widget* child = nullptr;
    for (const prism::Widget* widget = &view; widget != nullptr; child = widget, widget = widget->parent()) {
        if (!widget->visible()) return false;
        belongsToRoot = belongsToRoot || widget == root;
        if (child == nullptr) continue;
        if (const auto* pages = dynamic_cast<const prism::StackSwitcher*>(widget)) {
            const int index = pages->activeIndex();
            if (index < 0 || index >= pages->count() ||
                pages->children()[static_cast<std::size_t>(index)].get() != child) {
                return false;
            }
        }
        if (const auto* expander = dynamic_cast<const prism::Expander*>(widget);
            expander != nullptr && !expander->isExpanded()) {
            return false;
        }
    }
    return belongsToRoot;
}

} // namespace AE::PluginServices
