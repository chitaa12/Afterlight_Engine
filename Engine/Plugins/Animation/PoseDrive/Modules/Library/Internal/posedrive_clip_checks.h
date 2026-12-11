// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include <cstdint>
#include <span>
#include <unordered_set>

namespace AE::PoseDrive {

// Checking clips targets a batch independently of the table's focused row.
// Ids, not row indices, prevent a filter or sort from changing the targets.
class ClipChecks final {
public:
    [[nodiscard]] bool IsActive() const noexcept { return m_active; }
    [[nodiscard]] bool Contains(const std::uint64_t clip) const { return m_checked.contains(clip); }
    [[nodiscard]] bool All(std::span<const std::uint64_t> visible) const {
        if (visible.empty()) return false;
        for (const auto id : visible) {
            if (!Contains(id)) return false;
        }
        return true;
    }

    void Toggle(const std::uint64_t clip) {
        m_active = true;
        if (m_checked.erase(clip) == 0U) m_checked.insert(clip);
    }
    void SetVisible(std::span<const std::uint64_t> visible, const bool checked) {
        m_active = true;
        m_checked.clear();
        if (checked) m_checked.insert(visible.begin(), visible.end());
    }
    void RetainVisible(std::span<const std::uint64_t> visible) {
        if (m_checked.empty()) return;
        const std::unordered_set<std::uint64_t> visibleIds(visible.begin(), visible.end());
        std::erase_if(m_checked, [&visibleIds](const auto id) { return !visibleIds.contains(id); });
    }
    void UseFocusIfEmpty() noexcept {
        if (m_checked.empty()) m_active = false;
    }

private:
    std::unordered_set<std::uint64_t> m_checked;
    bool m_active = false;
};

} // namespace AE::PoseDrive
