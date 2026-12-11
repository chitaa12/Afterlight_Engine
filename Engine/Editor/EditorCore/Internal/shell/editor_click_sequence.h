// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#pragma once

#include <algorithm>
#include <cmath>
#include <memory>
#include <utility>

namespace AE::Editor {

/// Counts consecutive clicks for one window, not consecutive pointer presses.
class EditorClickSequence final {
public:
    using Target = std::weak_ptr<const void>;

    int Press(int button, double time, float x, float y, Target target, float pairSlop) {
        const auto sameTarget = SameTarget(m_previous.target, target);
        const double gap = time - m_previous.time;
        const bool continues = m_previous.button == button && sameTarget && !m_pending.active &&
            gap >= 0.0 && gap <= 0.4 && std::abs(x - m_previous.x) <= pairSlop && std::abs(y - m_previous.y) <= pairSlop;
        const int count = continues ? std::min(3, m_previous.count + 1) : 1;
        m_previous = Sample{};
        m_pending = Sample{std::move(target), button, time, x, y, count, true};
        return count;
    }

    void Move(float x, float y, float dragSlop) {
        const float dx = x - m_pending.x;
        const float dy = y - m_pending.y;
        if (m_pending.active && dx * dx + dy * dy >= dragSlop * dragSlop) Cancel();
    }

    int Release(int button, float x, float y, const Target& target, float dragSlop) {
        Move(x, y, dragSlop);
        if (!m_pending.active || button != m_pending.button || !SameTarget(m_pending.target, target)) {
            Cancel();
            return 0;
        }
        m_previous = std::move(m_pending);
        m_pending = Sample{};
        return m_previous.count;
    }

    void Cancel() {
        m_pending = Sample{};
        m_previous = Sample{};
    }

private:
    struct Sample final {
        Target target{};
        int button = -1;
        double time = 0.0;
        float x = 0.0F;
        float y = 0.0F;
        int count = 0;
        bool active = false;
    };

    static bool SameTarget(const Target& a, const Target& b) {
        const auto target = a.lock();
        return target && target == b.lock();
    }

    Sample m_previous{};
    Sample m_pending{};
};

} // namespace AE::Editor
