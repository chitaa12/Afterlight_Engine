// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <locale>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>

namespace AE::PoseDrive {

// Authored (source clip seconds, remaining metres) pairs. The last pair is the
// final plant. This maps entry only: the public playback request is a seek,
// not a continuous rate update, and repeating it would restart the event clock.
class StopDistanceProfile final {
public:
    [[nodiscard]] static std::optional<StopDistanceProfile> Parse(std::string_view text) {
        StopDistanceProfile result;
        if (text.size() > 4096U) return std::nullopt;
        while (!Trim(text).empty()) {
            if (result.m_count == result.m_keys.size()) return std::nullopt;
            const auto end = text.find(',');
            const auto field = text.substr(0, end);
            const auto separator = field.find(':');
            if (separator == std::string_view::npos) return std::nullopt;
            Key key;
            if (!Read(field.substr(0, separator), key.time) ||
                !Read(field.substr(separator + 1U), key.remaining)) return std::nullopt;
            if (result.m_count > 0U) {
                const Key& prior = result.m_keys[result.m_count - 1U];
                if (key.time <= prior.time || key.remaining >= prior.remaining) return std::nullopt;
            }
            result.m_keys[result.m_count++] = key;
            if (end == std::string_view::npos) break;
            text.remove_prefix(end + 1U);
            if (Trim(text).empty()) return std::nullopt;
        }
        if (result.m_count < 2U || result.m_keys[result.m_count - 1U].remaining != 0.0) return std::nullopt;
        return result;
    }

    [[nodiscard]] double EndSeconds() const noexcept { return m_keys[m_count - 1U].time; }

    [[nodiscard]] std::optional<double> EntrySeconds(const double remaining) const noexcept {
        if (!std::isfinite(remaining) || remaining < 0.0 || remaining > m_keys[0].remaining) return std::nullopt;
        const auto first = m_keys.begin();
        const auto last = first + static_cast<std::ptrdiff_t>(m_count);
        const auto right = std::lower_bound(first, last, remaining, [](const Key& key, const double value) {
            return key.remaining > value;
        });
        if (right == first) return first->time;
        if (right == last) return std::nullopt;
        const Key& left = *(right - 1);
        const double alpha = (left.remaining - remaining) / (left.remaining - right->remaining);
        return std::lerp(left.time, right->time, alpha);
    }

    [[nodiscard]] static std::string_view Trim(std::string_view text) noexcept {
        constexpr std::string_view spaces = " \t\r\n";
        const auto start = text.find_first_not_of(spaces);
        return start == std::string_view::npos ? std::string_view{} : text.substr(start, text.find_last_not_of(spaces) - start + 1U);
    }

    [[nodiscard]] static bool Read(std::string_view text, double& out) {
        text = Trim(text);
        if (text.empty()) return false;
        std::istringstream input{std::string(text)};
        input.imbue(std::locale::classic());
        return static_cast<bool>(input >> out) && input.eof() && std::isfinite(out) && out >= 0.0;
    }

private:
    struct Key { double time = 0.0; double remaining = 0.0; };
    StopDistanceProfile() = default;
    std::array<Key, 64> m_keys{};
    std::size_t m_count = 0;
};

struct StopDistanceEntry final {
    std::string clip;
    std::string parameter;
    StopDistanceProfile profile;
    double maxFollowRate = 0.0; // zero retains entry-only matching

    [[nodiscard]] static std::optional<StopDistanceEntry> Parse(std::string_view text) {
        if (text.size() > 4096U) return std::nullopt;
        const auto separator = text.find(';');
        if (separator == std::string_view::npos) return std::nullopt;
        const auto clip = StopDistanceProfile::Trim(text.substr(0, separator));
        text.remove_prefix(separator + 1U);
        const auto argument = text.find(';');
        if (argument == std::string_view::npos) return std::nullopt;
        const auto parameter = StopDistanceProfile::Trim(text.substr(0, argument));
        text.remove_prefix(argument + 1U);
        double maxFollowRate = 0.0;
        if (const auto rate = text.find(';'); rate != std::string_view::npos) {
            if (!StopDistanceProfile::Read(text.substr(0, rate), maxFollowRate) ||
                maxFollowRate < 0.01 || maxFollowRate > 16.0) return std::nullopt;
            text.remove_prefix(rate + 1U);
        }
        const auto profile = StopDistanceProfile::Parse(text);
        if (clip.empty() || parameter.empty() || !profile) return std::nullopt;
        return StopDistanceEntry{std::string(clip), std::string(parameter), *profile, maxFollowRate};
    }
};

} // namespace AE::PoseDrive
