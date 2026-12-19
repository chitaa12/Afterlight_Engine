// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#pragma once

#include "posedrive_stop_distance.h"

namespace AE::PoseDrive {

class StartDistanceProfile final {
public:
    [[nodiscard]] static std::optional<StartDistanceProfile> Parse(std::string_view text) {
        StartDistanceProfile profile;
        while (!StopDistanceProfile::Trim(text).empty()) {
            if (profile.m_count == profile.m_keys.size()) return std::nullopt;
            const auto end = text.find(',');
            const auto item = text.substr(0, end);
            const auto split = item.find(':');
            if (split == std::string_view::npos) return std::nullopt;
            Key key;
            if (!StopDistanceProfile::Read(item.substr(0, split), key.seconds) || !StopDistanceProfile::Read(item.substr(split + 1), key.metres)) return std::nullopt;
            if (profile.m_count == 0) {
                if (key.seconds != 0.0 || key.metres != 0.0) return std::nullopt;
            } else {
                const auto& prior = profile.m_keys[profile.m_count - 1];
                if (key.seconds <= prior.seconds || key.metres <= prior.metres) return std::nullopt;
            }
            profile.m_keys[profile.m_count++] = key;
            if (end == std::string_view::npos) break;
            text.remove_prefix(end + 1U);
            if (StopDistanceProfile::Trim(text).empty()) return std::nullopt;
        }
        if (profile.m_count < 2U) return std::nullopt;
        return profile;
    }

    [[nodiscard]] double EndSeconds() const noexcept { return m_keys[m_count - 1].seconds; }

    [[nodiscard]] double SecondsAt(const double metres) const noexcept {
        const auto begin = m_keys.begin();
        const auto end = begin + static_cast<std::ptrdiff_t>(m_count);
        const auto right = std::lower_bound(begin, end, metres, [](const Key& k, double value) {
            return k.metres < value;
        });
        if (right == begin) return 0.0;
        if (right == end) return EndSeconds();
        const Key& left = *(right - 1);
        return std::lerp(left.seconds, right->seconds, (metres - left.metres) / (right->metres - left.metres));
    }

private:
    struct Key { double seconds = 0.0; double metres = 0.0; };
    StartDistanceProfile() = default;
    std::array<Key, 64> m_keys{};
    std::size_t m_count = 0;
};

struct StartDistanceSettings final {
    std::string clip;
    std::string distance;
    double maxRate;
    StartDistanceProfile profile;

    [[nodiscard]] static std::optional<StartDistanceSettings> Parse(std::string_view text) {
        if (text.size() > 4096U) return std::nullopt;
        std::array<std::string_view, 3> tokens;
        for (auto& token : tokens) {
            const auto split = text.find(';');
            if (split == std::string_view::npos) return std::nullopt;
            token = StopDistanceProfile::Trim(text.substr(0, split));
            if (token.empty()) return std::nullopt;
            text.remove_prefix(split + 1);
        }
        double maxRate = 0.0;
        if (!StopDistanceProfile::Read(tokens[2], maxRate) || maxRate < 0.01 || maxRate > 16.0) return std::nullopt;
        const auto profile = StartDistanceProfile::Parse(text);
        if (!profile) return std::nullopt;
        return StartDistanceSettings{std::string(tokens[0]), std::string(tokens[1]), maxRate, *profile};
    }
};

} // namespace AE::PoseDrive
