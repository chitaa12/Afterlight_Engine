// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#pragma once

#include <ae_plugin.hpp>

#include <initializer_list>
#include <string>
#include <utility>
#include <vector>

namespace AE::PoseDrive {

#if defined(__ANDROID__)
inline constexpr bool kCompactPoseWorkbench = true;
#else
inline constexpr bool kCompactPoseWorkbench = false;
#endif

/// ScrollBox otherwise treats a long label's desired width as a content
/// minimum; cap the measured width so the form is arranged to the viewport.
inline ae::Widget CompactPoseForm(ae::Widget form) {
    return ae::Scroll().Add(form.FixedWidth(240.0));
}

/// Keep Save and the status line outside this work area. Instead of dividing a
/// short landscape surface into competing splitters, give each page its own slot.
inline ae::Widget CompactPoseWorkbench(
    std::initializer_list<std::pair<const char*, ae::Widget>> pages) {
    auto work = ae::VBox(4.0);
    auto stack = ae::Stack();
    std::vector<std::string> names;
    names.reserve(pages.size());
    for (const auto& [name, pane] : pages) {
        names.emplace_back(name);
        stack.Add(ae::Panel().Add(pane));
    }
    auto tabs = ae::Segmented(names, 0);
    tabs.OnChanged([stack](const ae::Event& event) mutable { stack.Selected(event.row); });
    work.Add(tabs);
    work.Add(stack, ae::Slot::Fill());
    return work;
}

} // namespace AE::PoseDrive
