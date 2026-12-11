// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "posedrive_takedown_contact.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace AE::PoseDrive {

TakedownAlignment AlignTakedown(const TakedownRow& row, const PlanarPose& attacker, const PlanarPose& victim) {
    TakedownAlignment out;
    if (!Math::IsFinite(attacker.position) || !Math::IsFinite(victim.position) || !std::isfinite(attacker.yaw) || !std::isfinite(victim.yaw)) {
        out.problem = "a pose is not finite";
        return out;
    }
    switch (row.anchor) {
    case AnchorSide::Between:
        out.anchor = AnchorBetween(attacker, victim);
        break;
    case AnchorSide::Attacker:
        out.anchor = attacker;
        break;
    case AnchorSide::Victim:
        out.anchor = victim;
        break;
    }
    // The placement and the correction do not depend on how long the clips are; any duration above 0 will do.
    const PairGroup::Started started =
        PairGroup::Start(std::make_shared<const InteractionSet>(row.pair), {GroupMember{row.attacker, "attacker", 1.0}, GroupMember{row.victim, "victim", 1.0}},
                         out.anchor, 0.0);
    if (started.group == nullptr) {
        out.problem = started.problem;
        return out;
    }
    const PairGroup& group = *started.group;
    out.attackerPlace = group.BasePlacement(row.attacker);
    // The victim is the follower: it is put where the correction has brought it to meet the attacker.
    out.victimPlace = group.Placement(row.victim, group.Duration());
    out.contactResidual = group.Residual(row.victim);
    out.attackerGap = Gap(attacker, out.attackerPlace);
    out.victimGap = Gap(victim, out.victimPlace);
    out.attackerReady = WithinGap(out.attackerGap, row.toleranceGround, row.toleranceGround, row.toleranceTurn);
    out.victimReady = WithinGap(out.victimGap, row.toleranceGround, row.toleranceGround, row.toleranceTurn);
    out.ready = out.attackerReady && out.victimReady;
    out.valid = true;
    return out;
}

PlanarPose StepToward(const PlanarPose& from, const PlanarPose& to, const float maxGround, const float maxTurn) noexcept {
    const float limitGround = std::isfinite(maxGround) ? std::max(maxGround, 0.0F) : 0.0F;
    const float limitTurn = std::isfinite(maxTurn) ? std::max(maxTurn, 0.0F) : 0.0F;
    const float dx = to.position.x - from.position.x;
    const float dz = to.position.z - from.position.z;
    const float ground = std::sqrt(dx * dx + dz * dz);
    const float fraction = ground <= limitGround || ground <= 0.0F ? 1.0F : limitGround / ground;
    PlanarPose out = from;
    out.position.x = from.position.x + dx * fraction;
    out.position.z = from.position.z + dz * fraction;
    out.position.y = from.position.y + (to.position.y - from.position.y) * fraction;
    const float turn = WrapAngle(to.yaw - from.yaw);
    out.yaw = WrapAngle(from.yaw + std::clamp(turn, -limitTurn, limitTurn));
    return out;
}

} // namespace AE::PoseDrive
