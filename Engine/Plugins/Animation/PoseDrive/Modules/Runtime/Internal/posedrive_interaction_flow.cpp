// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "posedrive_takedown_flow.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace AE::PoseDrive {

TakedownFlow::Started TakedownFlow::Begin(std::shared_ptr<const TakedownSet> set, const std::size_t row, const std::string& attacker,
                                          const std::string& victim, const ClipDurationFn& clipDuration, const double now,
                                          const TakedownFlowOptions& options) {
    Started out;
    if (set == nullptr || row >= set->rows.size()) {
        out.problem = "there is no such interaction row";
        return out;
    }
    if (std::string problem = ValidateTakedownSet(*set); !problem.empty()) {
        out.problem = "the set cannot be used: " + problem;
        return out;
    }
    if (attacker.empty() || victim.empty() || attacker == victim) {
        out.problem = "an interaction needs two different characters";
        return out;
    }
    if (!std::isfinite(now)) {
        out.problem = "the time must be finite";
        return out;
    }
    const TakedownRow& data = set->rows[row];
    double attackerSeconds = 0.0;
    double victimSeconds = 0.0;
    const InteractionRole* const attackerRole = FindRole(data.pair, data.attacker);
    const InteractionRole* const victimRole = FindRole(data.pair, data.victim);
    if (!clipDuration || !clipDuration(attackerRole->clip, attackerSeconds) || !(attackerSeconds > 0.0) ||
        !clipDuration(victimRole->clip, victimSeconds) || !(victimSeconds > 0.0)) {
        out.problem = "the clips of the row \"" + data.id + "\" are not known";
        return out;
    }
    auto flow = std::shared_ptr<TakedownFlow>(new TakedownFlow());
    flow->m_set = std::move(set);
    flow->m_row = row;
    flow->m_attacker = attacker;
    flow->m_victim = victim;
    flow->m_attackerSeconds = attackerSeconds;
    flow->m_victimSeconds = victimSeconds;
    flow->m_start = flow->m_last = now;
    flow->m_options = options;
    flow->m_options.approachSeconds = std::max(flow->m_options.approachSeconds, 0.0F);
    flow->m_options.approachSpeed = std::max(flow->m_options.approachSpeed, 0.0F);
    flow->m_options.approachTurnRate = std::max(flow->m_options.approachTurnRate, 0.0F);
    out.flow = std::move(flow);
    return out;
}

void TakedownFlow::ReportClipTime(const std::string_view character, const double clipTime) {
    if (m_sync == nullptr) {
        return;
    }
    if (const GroupMember* const member = m_sync->Group().MemberOfCharacter(character)) {
        m_sync->ReportClipTime(member->role, clipTime);
    }
}

void TakedownFlow::ReportLost(const std::string_view character) {
    if (m_state != FlowState::Approaching && m_state != FlowState::Playing) {
        return;
    }
    if (character != m_attacker && character != m_victim) {
        return;
    }
    if (!m_interruptAsked) {
        m_interruptAsked = true;
        m_pendingInterrupt = "the character \"" + std::string(character) + "\" is gone";
    }
}

void TakedownFlow::Interrupt(std::string reason) {
    if (m_state != FlowState::Approaching && m_state != FlowState::Playing) {
        return;
    }
    if (!m_interruptAsked) {
        m_interruptAsked = true;
        m_pendingInterrupt = reason.empty() ? "interrupted" : std::move(reason);
    }
}

FlowFrame TakedownFlow::End(const FlowState state, std::string reason, const PlanarPose& attackerPose, const PlanarPose& victimPose) {
    m_state = state;
    m_reason = std::move(reason);
    FlowFrame frame;
    frame.state = m_state;
    frame.reason = m_reason;
    frame.attacker.character = m_attacker;
    frame.attacker.role = Row().attacker;
    frame.victim.character = m_victim;
    frame.victim.role = Row().victim;
    if (m_handedOver) {
        return frame;
    }
    m_handedOver = true;
    // What happens to each character: the row's own handoffs when the clips had begun, and a plain release when nothing
    // had happened to them yet.
    const Handoff plain;
    const HandoffPair none{plain, plain};
    const HandoffPair& pair = state == FlowState::Finished ? Row().exit : (state == FlowState::Interrupted && m_playedAny ? Row().interrupted : none);
    const auto hand = [](CharacterDirective& directive, const Handoff& handoff, const PlanarPose& pose) {
        directive.phase = DirectivePhase::Handoff;
        directive.handoff = handoff;
        directive.worldImpulse = handoff.kind == HandoffKind::Ragdoll ? TransformPoint(PlanarPose{Math::Vector3{}, pose.yaw}, handoff.impulse) : Math::Vector3{};
    };
    hand(frame.attacker, pair.attacker, attackerPose);
    hand(frame.victim, pair.victim, victimPose);
    return frame;
}

FlowFrame TakedownFlow::Update(const double now, const PlanarPose& attackerPose, const PlanarPose& victimPose) {
    FlowFrame frame;
    frame.state = m_state;
    frame.reason = m_reason;
    frame.attacker.character = m_attacker;
    frame.attacker.role = Row().attacker;
    frame.victim.character = m_victim;
    frame.victim.role = Row().victim;
    if (m_state != FlowState::Approaching && m_state != FlowState::Playing) {
        return End(m_state, m_reason, attackerPose, victimPose);
    }
    if (m_interruptAsked) {
        return End(FlowState::Interrupted, m_pendingInterrupt, attackerPose, victimPose);
    }
    if (!std::isfinite(now)) {
        return End(FlowState::Aborted, "the time is not finite", attackerPose, victimPose);
    }
    const double dt = std::max(now - m_last, 0.0);
    m_last = now;

    if (m_state == FlowState::Approaching) {
        if (now - m_start > m_options.approachSeconds) {
            return End(FlowState::Aborted, "the characters did not get into place in time", attackerPose, victimPose);
        }
        const TakedownAlignment alignment = AlignTakedown(Row(), attackerPose, victimPose);
        if (!alignment.valid) {
            return End(FlowState::Aborted, alignment.problem, attackerPose, victimPose);
        }
        if (!alignment.ready) {
            frame.attacker.phase = DirectivePhase::Approach;
            frame.attacker.moveTo = StepToward(attackerPose, alignment.attackerPlace, static_cast<float>(m_options.approachSpeed * dt),
                                               static_cast<float>(m_options.approachTurnRate * dt));
            return frame;
        }
        // Both are in place: the clips begin around the anchor as it is now.
        PairGroup::Started started = PairGroup::Start(std::make_shared<const InteractionSet>(Row().pair),
                                                      {GroupMember{Row().attacker, m_attacker, m_attackerSeconds},
                                                       GroupMember{Row().victim, m_victim, m_victimSeconds}},
                                                      alignment.anchor, now);
        if (started.group == nullptr) {
            return End(FlowState::Aborted, started.problem, attackerPose, victimPose);
        }
        m_sync = std::make_shared<PairSync>(started.group, m_options.sync);
        m_state = FlowState::Playing;
        m_playedAny = true;
        frame.state = FlowState::Playing;
        for (CharacterDirective* const directive : {&frame.attacker, &frame.victim}) {
            directive->startClip = true;
        }
    }

    m_sync->ReportPose(Row().attacker, attackerPose);
    m_sync->ReportPose(Row().victim, victimPose);
    const SyncStep step = m_sync->Step(now);
    if (step.state == PairState::Finished) {
        return End(FlowState::Finished, {}, attackerPose, victimPose);
    }
    if (step.state == PairState::Interrupted) {
        return End(FlowState::Interrupted, step.reason, attackerPose, victimPose);
    }
    for (const RoleDirective& role : step.roles) {
        CharacterDirective& directive = role.role == Row().attacker ? frame.attacker : frame.victim;
        directive.phase = DirectivePhase::Play;
        directive.clip = FindRole(Row().pair, role.role)->clip;
        directive.clipTime = role.clipTime;
        directive.rate = role.rate;
        directive.seek = role.seek;
        directive.placement = role.placement;
    }
    return frame;
}

} // namespace AE::PoseDrive
