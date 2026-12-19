// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#pragma once

#include "posedrive_start_distance.h"
#include "posedrive_turn_preset.h"

#include <algorithm>
#include <array>
#include <numbers>
#include <string>
#include <utility>
#include <vector>

namespace AE::PoseDrive {

// A data-authored window. Lower edges inclusive; upper edges exclusive, except the natural 180° end.
struct MovementTurnProfile final {
    double minAngle{}, maxAngle{}, minSpeed{}, maxSpeed{}, plant{}, release{};
    std::string left, right;
    std::string gait;
    std::optional<StartDistanceProfile> leftTravel, rightTravel;
    [[nodiscard]] bool Covers(double angle, double speed) const noexcept {
        return angle >= minAngle && (angle < maxAngle || (maxAngle == 180.0 && angle <= maxAngle)) &&
            speed >= minSpeed && speed < maxSpeed;
    }
    [[nodiscard]] bool Overlaps(const MovementTurnProfile& b) const noexcept {
        return std::max(minAngle,b.minAngle) < std::min(maxAngle,b.maxAngle) &&
            std::max(minSpeed,b.minSpeed) < std::min(maxSpeed,b.maxSpeed);
    }
    [[nodiscard]] bool HasClip(std::string_view id) const noexcept { return id == left || id == right; }
};

inline bool AppendTurnProfiles(std::string_view text, std::string_view gait, std::vector<MovementTurnProfile>& out) {
    if (text.size() > 512) return false;
    if (StopDistanceProfile::Trim(text).empty()) return true;
    for (;;) {
        if (out.size() >= 24) return false;
        const auto end = text.find('|');
        auto row = StopDistanceProfile::Trim(text.substr(0,end));
        std::array<std::string_view,10> column;
        std::size_t count=0;
        for (;;) {
            if (count == column.size()) return false;
            const auto split = row.find(';');
            column[count] = StopDistanceProfile::Trim(row.substr(0,split));
            if (column[count++].empty()) return false;
            if (split == std::string_view::npos) break;
            row.remove_prefix(split+1);
        }
        if (count != 8 && count != 10) return false;
        MovementTurnProfile profile;
        if (!StopDistanceProfile::Read(column[0],profile.minAngle) ||
            !StopDistanceProfile::Read(column[1],profile.maxAngle) ||
            !StopDistanceProfile::Read(column[2],profile.minSpeed) ||
            !StopDistanceProfile::Read(column[3],profile.maxSpeed) ||
            !StopDistanceProfile::Read(column[6],profile.plant) ||
            !StopDistanceProfile::Read(column[7],profile.release)) return false;
        if (profile.minAngle <= 0 || profile.maxAngle > 180 || profile.minAngle >= profile.maxAngle ||
            profile.minSpeed <= 0 || profile.minSpeed >= profile.maxSpeed || profile.maxSpeed > 100 ||
            profile.release < .05 || profile.release > 5 ||
            profile.plant >= profile.release || (profile.plant > 0 && profile.minAngle < 90)) return false;
        if (count == 10) {
            // Continuous cuts follow achieved travel, not the rear-turn brake clock.
            if (profile.plant > 0 || (column[8] == "-" && column[9] == "-")) return false;
            const auto readTravel = [&](std::string_view text, std::optional<StartDistanceProfile>& travel) {
                if (text == "-") return true;
                travel = StartDistanceProfile::Parse(text);
                return travel && std::abs(travel->EndSeconds()-profile.release) <= 1.e-6;
            };
            if (!readTravel(column[8],profile.leftTravel) || !readTravel(column[9],profile.rightTravel))
                return false;
        }
        profile.left = column[4];
        profile.right = column[5];
        profile.gait = gait;
        if (std::ranges::any_of(out,[&](const auto& existing) { return existing.Overlaps(profile); })) return false;
        out.push_back(std::move(profile));
        if (end == std::string_view::npos) return true;
        text.remove_prefix(end+1);
    }
}

inline bool DecodeTurnPreset(const TurnPreset& preset, std::vector<MovementTurnProfile>& profiles) {
    if (preset.id.empty() || preset.id.size()>kMaximumTurnPresetId || preset.id==kLegacyTurnPreset ||
        StopDistanceProfile::Trim(preset.id)!=preset.id ||
        std::ranges::any_of(preset.id,[](unsigned char c){ return c<32U || c==127U || c=='|' || c==','; }) ||
        !std::isfinite(preset.rearm) || preset.rearm<0 || preset.rearm>90 ||
        !std::isfinite(preset.seam) || preset.seam<0 || preset.seam>30 ||
        !std::isfinite(preset.rate) || preset.rate<.01 || preset.rate>16 ||
        !std::isfinite(preset.settle) || preset.settle<0 || preset.settle>1) return false;
    std::vector<MovementTurnProfile> decoded;
    for (std::size_t i=0;i<kTurnGaits.size();++i)
        if (!AppendTurnProfiles(preset.rows[i],kTurnGaits[i],decoded)) return false;
    if (decoded.empty() || std::ranges::any_of(decoded,[&](const auto& p) {
        return p.minAngle<=preset.rearm || p.left==p.right;
    })) return false;
    profiles=std::move(decoded);
    return true;
}

[[nodiscard]] inline double TurnSignedAngle(double x,double z,double toX,double toZ) noexcept {
    return std::atan2(z*toX-x*toZ,x*toX+z*toZ)*(180.0/std::numbers::pi);
}
[[nodiscard]] inline bool TurnUsesRight(double signedAngle,double seam,bool preferRight) noexcept {
    return std::abs(signedAngle) >= 180.0-seam ? preferRight : signedAngle > 0;
}

} // namespace AE::PoseDrive
