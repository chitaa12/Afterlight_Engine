// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "posedrive_takedown_driver.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace AE::PoseDrive {

TakedownDriver::Started TakedownDriver::Start(std::shared_ptr<const TakedownSet> set, const std::size_t row, const std::string& attacker,
                                               const std::string& victim, const ClipDurationFn& clipDuration,
                                               std::shared_ptr<CharacterWorld> world, const double now, const TakedownDriverOptions& options) {
    Started result;
    if (world == nullptr) {
        result.problem = "there is no world to act in";
        return result;
    }
    TakedownFlow::Started flow = TakedownFlow::Begin(std::move(set), row, attacker, victim, clipDuration, now, options.flow);
    if (!flow.problem.empty()) {
        result.problem = std::move(flow.problem);
        return result;
    }
    PlanarPose pose;
    if (!world->PoseOf(attacker, pose)) {
        result.problem = "the attacker \"" + attacker + "\" is not in the world";
        return result;
    }
    if (!world->PoseOf(victim, pose)) {
        result.problem = "the victim \"" + victim + "\" is not in the world";
        return result;
    }
    std::shared_ptr<TakedownDriver> driver(new TakedownDriver());
    driver->m_flow = std::move(flow.flow);
    driver->m_world = std::move(world);
    driver->m_options = options;
    driver->m_attacker = attacker;
    driver->m_victim = victim;
    result.driver = std::move(driver);
    return result;
}

void TakedownDriver::Refuse(DriverReport& report, std::string what) {
    if (std::ranges::find(m_refused, what) == m_refused.end()) {
        m_refused.push_back(what);
        report.refused.push_back(std::move(what));
    }
}

void TakedownDriver::Interrupt(std::string reason) {
    if (!m_finished) {
        m_flow->Interrupt(std::move(reason));
    }
}

void TakedownDriver::Act(const CharacterDirective& directive, DriverReport& report) {
    const std::string& who = directive.character;
    float& lastRate = who == m_attacker ? m_attackerRate : m_victimRate;
    switch (directive.phase) {
        case DirectivePhase::None:
            return;
        case DirectivePhase::Approach:
            if (!m_world->Place(who, directive.moveTo)) {
                Refuse(report, "could not place " + who);
            }
            return;
        case DirectivePhase::Play: {
            if (directive.startClip) {
                lastRate = directive.rate;
                if (!m_world->PlayClip(who, directive.clip, directive.clipTime, directive.rate, false, m_options.startFadeSeconds)) {
                    Refuse(report, "could not play the clip " + directive.clip + " on " + who);
                }
            } else if (directive.seek || std::abs(directive.rate - lastRate) > 1.0e-3F) {
                lastRate = directive.rate;
                if (!m_world->PlayClip(who, directive.clip, directive.clipTime, directive.rate, false, 0.0F)) {
                    Refuse(report, "could not play the clip " + directive.clip + " on " + who);
                }
            }
            if (!m_world->Place(who, directive.placement)) {
                Refuse(report, "could not place " + who);
            }
            return;
        }
        case DirectivePhase::Handoff: {
            const Handoff& handoff = directive.handoff;
            switch (handoff.kind) {
                case HandoffKind::Release:
                    static_cast<void>(m_world->ReleaseClip(who, handoff.blend));
                    break;
                case HandoffKind::Clip:
                    if (!m_world->PlayClip(who, handoff.clip, 0.0, 1.0F, false, handoff.blend)) {
                        Refuse(report, "could not play the clip " + handoff.clip + " on " + who);
                        static_cast<void>(m_world->ReleaseClip(who, handoff.blend));
                    }
                    break;
                case HandoffKind::Ragdoll:
                    if (m_world->CanRagdoll() && m_world->Ragdoll(who, directive.worldImpulse, handoff.blend)) {
                        static_cast<void>(m_world->ReleaseClip(who, 0.0F));
                    } else {
                        report.ragdollUnavailable.push_back(who);
                        static_cast<void>(m_world->ReleaseClip(who, handoff.blend));
                    }
                    break;
            }
            return;
        }
    }
}

DriverReport TakedownDriver::Update(const double now) {
    if (m_finished) {
        DriverReport again = m_final;
        again.ragdollUnavailable.clear();
        again.refused.clear();
        return again;
    }
    DriverReport report;
    PlanarPose attackerPose;
    PlanarPose victimPose;
    if (!m_world->PoseOf(m_attacker, attackerPose)) {
        m_flow->ReportLost(m_attacker);
        attackerPose = PlanarPose{};
    }
    if (!m_world->PoseOf(m_victim, victimPose)) {
        m_flow->ReportLost(m_victim);
        victimPose = PlanarPose{};
    }
    if (m_flow->State() == FlowState::Playing) {
        double seconds = 0.0;
        if (m_world->ClipTime(m_attacker, seconds)) {
            m_flow->ReportClipTime(m_attacker, seconds);
        }
        if (m_world->ClipTime(m_victim, seconds)) {
            m_flow->ReportClipTime(m_victim, seconds);
        }
    }
    const FlowFrame frame = m_flow->Update(now, attackerPose, victimPose);
    Act(frame.attacker, report);
    Act(frame.victim, report);
    report.state = frame.state;
    report.reason = frame.reason;
    report.finished = frame.state == FlowState::Finished || frame.state == FlowState::Interrupted || frame.state == FlowState::Aborted;
    if (report.finished) {
        m_finished = true;
        m_final = report;
    }
    return report;
}

} // namespace AE::PoseDrive
