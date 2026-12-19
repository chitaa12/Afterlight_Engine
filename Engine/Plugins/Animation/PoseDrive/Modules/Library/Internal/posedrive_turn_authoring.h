// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#pragma once

#include "posedrive_feature_vector.h"
#include "posedrive_movement_turn.h"

#include <iomanip>
#include <locale>
#include <sstream>

namespace AE::PoseDrive {

inline std::string TurnNumber(double n, int digits = 6) {
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::fixed << std::setprecision(digits) << n;
    auto result = out.str();
    while (result.back() == '0') result.pop_back();
    if (result.back() == '.') result.pop_back();
    return result;
}

struct TurnTravelResult final {
    std::string text, error;
    std::size_t keys = 0;
    double metres = 0;
};

// Samples the original travelling take, not the in-place playback variant.
// Flat segments cannot be inverted by the current distance-at-time playback.
inline TurnTravelResult AuthorTurnTravel(const PoseClip& clip, const std::string& joint, const std::string_view up,
    const double start, const double release, const double hz) {
    const auto failure = [](const char* message) { return TurnTravelResult{{},message}; };
    if (!clip.Skeletal() || clip.Bones().size() > 1024) return failure("Use a skeletal travelling clip.");
    if (!std::isfinite(start) || !std::isfinite(release) || !std::isfinite(hz) ||
        start < 0 || release < .05 || release > 5 || hz < 1 || hz > 240 ||
        !std::isfinite(clip.Duration()) || start+release > clip.Duration()+1.e-6)
        return failure("Source crop and release must fit inside the travelling clip.");
    if (up != "X" && up != "Y" && up != "Z") return failure("Choose the source up axis.");
    const auto index = FindSchemaJoint(clip.Bones(),joint);
    if (!index) return failure("Travel joint not found in source. Choose its moving root or hips.");
    struct Key { double t,d; };
    std::vector<LocalTransform> local;
    std::vector<WorldBone> world;
    std::vector<Key> keys{{0,0}};
    const auto count = static_cast<unsigned>(std::ceil(hz*release));
    Math::Vector3 previous{};
    double distance = 0;
    for (unsigned i=0;i<=count;++i) {
        const double time = release*i/count;
        if (!PoseSkeleton(clip,std::min(start+time,clip.Duration()),false,local,world) ||
            static_cast<std::size_t>(*index)>=world.size())
            return failure("Could not sample the source pose.");
        const auto position = world[static_cast<std::size_t>(*index)].position;
        if (!Math::IsFinite(position)) return failure("Non-finite source trajectory.");
        if (i) {
            const double x=double(position.x)-previous.x, y=double(position.y)-previous.y, z=double(position.z)-previous.z;
            const double delta=up=="X" ? std::hypot(y,z) : up=="Y" ? std::hypot(x,z) : std::hypot(x,y);
            // Reject non-invertible samples; don't manufacture travel for a stopped foot or clip.
            if (delta <= 1.e-5) return failure("Source is stationary in this crop. Use a moving take or adjust the crop.");
            distance+=delta;
            keys.push_back({time,distance});
        }
        previous=position;
    }
    std::vector<std::size_t> keep{0,keys.size()-1};
    const double tolerance=.5/hz;
    for (;;) {
        double maxError=tolerance;
        std::size_t insertion=0,worst=0;
        for (std::size_t k=1;k<keep.size();++k) {
            const auto& a=keys[keep[k-1]];
            const auto& b=keys[keep[k]];
            for (std::size_t i=keep[k-1]+1;i<keep[k];++i) {
                const double approximate=std::lerp(a.t,b.t,(keys[i].d-a.d)/(b.d-a.d));
                const double error=std::abs(approximate-keys[i].t);
                if (error>maxError) { maxError=error;insertion=k;worst=i; }
            }
        }
        if (!insertion) break;
        if (keep.size()==64) return failure("This crop needs over 64 keys. Shorten it or reduce the schema sample rate.");
        keep.insert(keep.begin()+static_cast<std::ptrdiff_t>(insertion),worst);
    }
    std::string text="0:0";
    for (std::size_t k=1;k<keep.size();++k) {
        const auto& key=keys[keep[k]];
        text+=","+TurnNumber(key.t)+":"+TurnNumber(key.d,5);
    }
    if (!StartDistanceProfile::Parse(text)) return failure("Curve cannot be represented at the current precision.");
    return {std::move(text),{},keep.size(),distance};
}

inline std::string CombineAuthoredTurnRow(std::string_view original, const std::string& row,
    bool replace, std::string& merged) {
    std::vector<MovementTurnProfile> next;
    if (!AppendTurnProfiles(row,"",next) || next.size()!=1) return "The generated turn row is invalid.";
    const auto& n=next.front();
    merged.clear();
    while (!StopDistanceProfile::Trim(original).empty()) {
        const auto sep=original.find('|');
        const auto oldText=StopDistanceProfile::Trim(original.substr(0,sep));
        std::vector<MovementTurnProfile> old;
        if (!AppendTurnProfiles(oldText,"",old) || old.size()!=1) return "Existing turn profiles are invalid; nothing was changed.";
        const auto& o=old.front();
        if (o.Overlaps(n)) {
            if (!replace || o.minAngle!=n.minAngle || o.maxAngle!=n.maxAngle ||
                o.minSpeed!=n.minSpeed || o.maxSpeed!=n.maxSpeed)
                return "The angle/speed window overlaps an existing profile. Nothing was changed.";
        } else {
            if (!merged.empty()) merged+='|';
            merged+=oldText;
        }
        if (sep==std::string_view::npos) break;
        original.remove_prefix(sep+1);
    }
    if (!merged.empty()) merged+='|';
    merged+=row;
    if (merged.size()>512) return "This gait would exceed 512 characters. Shorten the curves or remove an unused profile.";
    next.clear();
    if (!AppendTurnProfiles(merged,"",next)) return "Profiles cannot be combined.";
    return {};
}

} // namespace AE::PoseDrive
