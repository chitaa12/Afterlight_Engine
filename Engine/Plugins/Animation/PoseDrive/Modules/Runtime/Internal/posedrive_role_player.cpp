// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "posedrive_role_player.h"

#include "posedrive_config.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace AE::PoseDrive {

namespace {

constexpr double kActiveThreshold = 0.5;
constexpr double kMinimumRate = 0.25;
constexpr double kMaximumRate = 4.0;
constexpr float kMaximumSeconds = 10.0F;

[[nodiscard]] bool GoodParameters(const std::string& name) noexcept {
    return !name.empty() && name.size() <= kMaximumIdentifierBytes &&
           std::ranges::none_of(name, [](const char c) { return static_cast<unsigned char>(c) < 0x20U; });
}

} // namespace

std::string ValidateRoleSettings(const RoleSettings& settings, const InteractionLibrary& library, const ClipByName& clipOf) {
    if (!GoodParameters(settings.parameters)) {
        return "the number names (parameters) must be 1 to 64 characters without control characters";
    }
    if (!(settings.driftSeconds > 0.0F) || settings.driftSeconds > kMaximumSeconds) {
        return "drift must be above 0 and at most 10 seconds";
    }
    if (!(settings.fadeSeconds >= 0.0F) || settings.fadeSeconds > kMaximumSeconds) {
        return "fade must be from 0 to 10 seconds";
    }
    if (settings.set.empty()) {
        return "no interaction set is named";
    }
    const std::shared_ptr<const InteractionSet> set = library.Find(settings.set);
    if (set == nullptr) {
        return "the interaction set \"" + settings.set + "\" is not in the project";
    }
    const InteractionRole* role = FindRole(*set, settings.role);
    if (role == nullptr) {
        return "the interaction set \"" + settings.set + "\" has no role \"" + settings.role + "\"";
    }
    if (!clipOf || clipOf(role->clip) == 0U) {
        return "the clip \"" + role->clip + "\" of the role \"" + settings.role + "\" is not in the animation library";
    }
    return {};
}

ClipGuid PickInteractionClip(const InteractionSet& set, const std::string& parameters, const ClipByName& clipOf, const NumberByName& number, std::string& note) {
    double role = 0.0;
    if (!number || !number(parameters + ".role", role) || !std::isfinite(role)) {
        note = "the graph has no number " + parameters + ".role (the place of this character's role in the interaction, from 0)";
        return 0U;
    }
    const double rounded = std::round(role);
    if (rounded < 0.0 || rounded >= static_cast<double>(set.roles.size())) {
        note = parameters + ".role is " + std::to_string(role) + ", but the interaction has " + std::to_string(set.roles.size()) + " roles";
        return 0U;
    }
    const InteractionRole& chosen = set.roles[static_cast<std::size_t>(rounded)];
    const ClipGuid clip = clipOf ? clipOf(chosen.clip) : 0U;
    if (clip == 0U) {
        note = "the clip \"" + chosen.clip + "\" of the role \"" + chosen.id + "\" is not in the animation library";
    }
    return clip;
}

std::string ValidateInteractionNode(const RoleSettings& settings, const InteractionLibrary& library, const ClipByName& clipOf) {
    if (!GoodParameters(settings.parameters)) {
        return "the number names (parameters) must be 1 to 64 characters without control characters";
    }
    if (!(settings.driftSeconds > 0.0F) || settings.driftSeconds > kMaximumSeconds) {
        return "drift must be above 0 and at most 10 seconds";
    }
    if (!(settings.fadeSeconds >= 0.0F) || settings.fadeSeconds > kMaximumSeconds) {
        return "fade must be from 0 to 10 seconds";
    }
    if (settings.set.empty()) {
        return "no interaction is chosen";
    }
    const std::shared_ptr<const InteractionSet> set = library.Find(settings.set);
    if (set == nullptr) {
        return "the interaction \"" + settings.set + "\" is not in the project";
    }
    if (set->library.empty()) {
        return "the interaction \"" + settings.set + "\" has no animation library: choose one in its editor";
    }
    for (const InteractionRole& role : set->roles) {
        if (!clipOf || clipOf(role.clip) == 0U) {
            return "the clip \"" + role.clip + "\" of the role \"" + role.id + "\" is not in the animation library " + set->library;
        }
    }
    return {};
}

ResolvedRole ResolveTakedownRole(const TakedownRoleSettings& settings, const TakedownLibrary& library, const ClipByName& clipOf) {
    ResolvedRole resolved;
    resolved.settings.parameters = settings.parameters;
    resolved.settings.driftSeconds = settings.driftSeconds;
    resolved.settings.fadeSeconds = settings.fadeSeconds;
    resolved.settings.set = settings.set;
    // Number names, drift and fade are checked as for an interaction role.
    if (!GoodParameters(settings.parameters)) {
        resolved.problem = "the number names (parameters) must be 1 to 64 characters without control characters";
    } else if (!(settings.driftSeconds > 0.0F) || settings.driftSeconds > kMaximumSeconds) {
        resolved.problem = "drift must be above 0 and at most 10 seconds";
    } else if (!(settings.fadeSeconds >= 0.0F) || settings.fadeSeconds > kMaximumSeconds) {
        resolved.problem = "fade must be from 0 to 10 seconds";
    } else if (settings.set.empty()) {
        resolved.problem = "no interaction set is named";
    } else if (settings.side != "attacker" && settings.side != "victim") {
        resolved.problem = "side must be \"attacker\" or \"victim\"";
    }
    if (!resolved.problem.empty()) {
        return resolved;
    }
    const std::shared_ptr<const TakedownSet> set = library.Find(settings.set);
    if (set == nullptr) {
        resolved.problem = "the interaction set \"" + settings.set + "\" is not in the project";
        return resolved;
    }
    const TakedownRow* row = FindRow(*set, settings.row);
    if (row == nullptr) {
        resolved.problem = "the interaction set \"" + settings.set + "\" has no row \"" + settings.row + "\"";
        return resolved;
    }
    const std::string& roleId = settings.side == "attacker" ? row->attacker : row->victim;
    const InteractionRole* role = FindRole(row->pair, roleId);
    if (role == nullptr) {
        resolved.problem = "the row \"" + settings.row + "\" has no role \"" + roleId + "\"";
        return resolved;
    }
    resolved.clip = clipOf ? clipOf(role->clip) : 0U;
    if (resolved.clip == 0U) {
        resolved.problem = "the clip \"" + role->clip + "\" of the " + settings.side + " is not in the animation library";
        return resolved;
    }
    resolved.settings.set = settings.set + "/" + settings.row;
    resolved.settings.role = settings.side;
    return resolved;
}

namespace {

[[nodiscard]] std::string RowTally(const TakedownSet& set) {
    return std::to_string(set.rows.size()) + (set.rows.size() == 1U ? " row" : " rows");
}

} // namespace

ClipGuid PickTakedownClip(const TakedownSet& set, const std::string& parameters, const ClipByName& clipOf, const NumberByName& number,
                         std::string& note, const std::string_view requiredVariant) {
    double side = 0.0;
    if (!number || !number(parameters + ".side", side) || !std::isfinite(side)) {
        note = "the graph has no number " + parameters + ".side (0 the attacker, 1 the victim)";
        return 0U;
    }
    const double roundedSide = std::round(side);
    if (roundedSide != 0.0 && roundedSide != 1.0) {
        note = parameters + ".side is " + std::to_string(side) + ", it must be 0 (attacker) or 1 (victim)";
        return 0U;
    }
    double row = 0.0;
    if (!number(parameters + ".row", row) || !std::isfinite(row)) {
        if (set.rows.size() != 1U) {
            note = "the graph has no number " + parameters + ".row (the row's place in the set, which has " + RowTally(set) + ")";
            return 0U;
        }
        row = 0.0;
    }
    const double roundedRow = std::round(row);
    if (roundedRow < 0.0 || roundedRow >= static_cast<double>(set.rows.size())) {
        note = parameters + ".row is " + std::to_string(row) + ", but the set has " + RowTally(set);
        return 0U;
    }
    const TakedownRow& chosen = set.rows[static_cast<std::size_t>(roundedRow)];
    if (!requiredVariant.empty() && chosen.id != requiredVariant) {
        note = "the running session uses another Interaction variant";
        return 0U;
    }
    const std::string& roleId = roundedSide == 0.0 ? chosen.attacker : chosen.victim;
    const InteractionRole* role = FindRole(chosen.pair, roleId);
    const ClipGuid clip = role != nullptr && clipOf ? clipOf(role->clip) : 0U;
    if (clip == 0U) {
        note = "the clip of the " + std::string(roundedSide == 0.0 ? "attacker" : "victim") + " of row \"" + chosen.id + "\" is not in the animation library";
    }
    return clip;
}

std::string ValidateTakedownNode(const TakedownRoleSettings& settings, const TakedownLibrary& library, const ClipByName& clipOf) {
    if (!GoodParameters(settings.parameters)) {
        return "the number names (parameters) must be 1 to 64 characters without control characters";
    }
    if (!(settings.driftSeconds > 0.0F) || settings.driftSeconds > kMaximumSeconds) {
        return "drift must be above 0 and at most 10 seconds";
    }
    if (!(settings.fadeSeconds >= 0.0F) || settings.fadeSeconds > kMaximumSeconds) {
        return "fade must be from 0 to 10 seconds";
    }
    if (settings.set.empty()) {
        return "no interaction is chosen";
    }
    const std::shared_ptr<const TakedownSet> set = library.Find(settings.set);
    if (set == nullptr) {
        return "the interaction \"" + settings.set + "\" is not in the project";
    }
    if (set->library.empty()) {
        return "the interaction \"" + settings.set + "\" has no animation library: choose one in its editor";
    }
    for (const TakedownRow& row : set->rows) {
        for (const std::string* roleId : {&row.attacker, &row.victim}) {
            const InteractionRole* role = FindRole(row.pair, *roleId);
            if (role != nullptr && (!clipOf || clipOf(role->clip) == 0U)) {
                return "the clip \"" + role->clip + "\" of the row \"" + row.id + "\" is not in the animation library " + set->library;
            }
        }
    }
    return {};
}

RolePlayer::RolePlayer(RoleSettings settings, const ClipGuid clip) : m_settings(std::move(settings)), m_clip(clip) {}

RolePlayer::RolePlayer(RoleSettings settings, ClipPicker pick) : m_settings(std::move(settings)), m_pick(std::move(pick)) {}

std::optional<Playback> RolePlayer::Step(const RoleInput& input) {
    const auto number = [&](const char* suffix, double& value) {
        return input.numberParameter && input.numberParameter(m_settings.parameters + "." + suffix, value) && std::isfinite(value);
    };
    double active = 0.0;
    if (!number("active", active)) {
        m_active = false;
        m_note = "the graph has no number " + m_settings.parameters + ".active";
        return std::nullopt;
    }
    if (active < kActiveThreshold) {
        m_active = false;
        m_note = "the pair is not on";
        return std::nullopt;
    }
    m_active = true;
    if (m_pick) {
        std::string note;
        m_clip = m_pick(input.numberParameter, note);
        if (m_clip == 0U) {
            m_note = std::move(note);
            return std::nullopt;
        }
    }
    double time = 0.0;
    m_hasTime = number("time", time);
    m_lastTime = m_hasTime ? std::max(time, 0.0) : 0.0;
    double rate = 1.0;
    if (number("rate", rate)) {
        m_rate = std::clamp(rate, kMinimumRate, kMaximumRate);
    } else {
        m_rate = 1.0;
    }
    const auto speed = static_cast<float>(m_rate);
    if (!input.playing || input.playingClip != m_clip) {
        m_sentRate = m_rate;
        m_note = "starting the clip at " + std::to_string(m_lastTime) + " s";
        return Playback{m_clip, m_lastTime, speed, false, m_settings.fadeSeconds};
    }
    if (m_hasTime && std::abs(input.playingTimeSeconds - m_lastTime) > static_cast<double>(m_settings.driftSeconds)) {
        m_sentRate = m_rate;
        m_note = "the clip drifted " + std::to_string(input.playingTimeSeconds - m_lastTime) + " s, put back";
        return Playback{m_clip, m_lastTime, speed, false, 0.0F};
    }
    if (std::abs(m_rate - m_sentRate) > 1.0e-3) {
        m_sentRate = m_rate;
        m_note = "the rate is now " + std::to_string(m_rate);
        return Playback{m_clip, input.playingTimeSeconds, speed, false, 0.0F};
    }
    m_note = "in step";
    return std::nullopt;
}

std::string RolePlayer::Explain() const {
    std::string text = "role " + m_settings.role + " of " + m_settings.set + ": ";
    text += m_active ? "on" : "off";
    text += ", " + (m_note.empty() ? std::string("not stepped yet") : m_note);
    return text;
}

} // namespace AE::PoseDrive
