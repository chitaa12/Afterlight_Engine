// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <utility>

namespace AE::PluginServices {

/// Presentation frames, not graph steps. Ordinals remain stable after the rolling window trims.
template<class Frame>
class ReplayBuffer final {
public:
    bool Push(Frame frame, const std::size_t bytes) {
        if (!std::isfinite(frame.seconds) || bytes > kBytes ||
            (!m_frames.empty() && (frame.renderedFrame <= m_frames.back().frame.renderedFrame ||
                                   frame.seconds < m_frames.back().frame.seconds))) return false;
        m_used += bytes;
        m_frames.push_back({std::move(frame), bytes});
        ++m_newest;
        while (m_frames.size() > kMaximumFrames || m_used > kBytes ||
               m_frames.back().frame.seconds - m_frames.front().frame.seconds > kSeconds) {
            m_used -= m_frames.front().bytes;
            m_frames.pop_front();
        }
        return true;
    }

    [[nodiscard]] std::uint64_t Oldest() const noexcept { return m_frames.empty() ? 0U : m_newest - m_frames.size() + 1U; }
    [[nodiscard]] std::uint64_t Newest() const noexcept { return m_newest; }
    [[nodiscard]] const Frame* Find(const std::uint64_t ordinal, std::uint64_t& displayed) const noexcept {
        if (m_frames.empty()) { displayed = 0U; return nullptr; }
        displayed = ordinal == 0U ? m_newest : std::clamp(ordinal, Oldest(), m_newest);
        return &m_frames[static_cast<std::size_t>(displayed - Oldest())].frame;
    }
    static constexpr std::size_t kMaximumFrames = 1440U;
    static constexpr std::size_t kBytes = 8U * 1024U * 1024U;
    static constexpr double kSeconds = 10.0;

private:
    struct Entry { Frame frame; std::size_t bytes; };
    std::deque<Entry> m_frames;
    std::uint64_t m_newest = 0U;
    std::size_t m_used = 0U;
};

} // namespace AE::PluginServices
