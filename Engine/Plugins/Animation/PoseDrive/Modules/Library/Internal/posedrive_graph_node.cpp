// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "posedrive_graph_node.h"
#include "posedrive_library_clips.h"
#include "posedrive_live_trace.h"

#include "ae_plugin.hpp"
#include "posedrive_clip_names.h"
#include "posedrive_pose_search_fields.h"
#include "posedrive_pose_search_node.h"
#include "posedrive_role_player.h"
#include "posedrive_runtime_databases.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <iterator>
#include <set>
#include <string>
#include <vector>

namespace AE::PoseDrive {

namespace {

/// The node's settings as the runtime reads them.
/// Why the node's `environment.profile` cannot be used (empty: it can, or there is none).
std::string ProfileProblem(const ae::GraphNode& node) {
    std::string id;
    if (!node.Text("environment.profile", id) || id.empty() || LoadedEnvironments()->Find(id) != nullptr) {
        return {};
    }
    return "the environment profile \"" + id + "\" is not in the project";
}

std::vector<NodeSetting> ReadSettings(const ae::GraphNode& node) {
    std::vector<NodeSetting> settings;
    for (std::uint32_t i = 0U; i < node.SettingCount(); ++i) {
        std::int32_t kind = AE_GRAPH_SETTING_FLOAT;
        NodeSetting setting;
        setting.name = node.SettingName(i, &kind);
        if (kind == AE_GRAPH_SETTING_TEXT) {
            setting.kind = SettingKind::Text;
            static_cast<void>(node.Text(setting.name.c_str(), setting.text));
        } else {
            setting.kind = kind == AE_GRAPH_SETTING_BOOL ? SettingKind::Bool : SettingKind::Float;
            setting.value = static_cast<float>(node.NumberOr(setting.name.c_str(), 0.0));
        }
        settings.push_back(std::move(setting));
    }
    // An environment profile gives every probe and shape distance; the node's own settings after it win.
    for (auto it = settings.begin(); it != settings.end(); ++it) {
        if (it->name != "environment.profile") {
            continue;
        }
        const std::shared_ptr<const EnvironmentProfile> profile = LoadedEnvironments()->Find(it->text);
        settings.erase(it);
        if (profile != nullptr) {
            std::vector<NodeSetting> base = NodeSettingsOfProfile(*profile);
            settings.insert(settings.begin(), std::make_move_iterator(base.begin()), std::make_move_iterator(base.end()));
        }
        break;
    }
    return settings;
}

class Instance final : public ae::GraphNodeInstance {
public:
    explicit Instance(std::unique_ptr<PoseSearchNode> node) : m_node(std::move(node)) {}

    [[nodiscard]] std::unique_ptr<ae::GraphNodeInstance> Clone() const override {
        return std::make_unique<Instance>(m_node->Clone());
    }
    [[nodiscard]] bool Step(const ae::GraphContext& context, const AeGraphStep& step, AeGraphPlayback& out) override {
        StepInput input;
        input.deltaSeconds = step.deltaSeconds;
        input.playing = step.playing != 0;
        input.playingClip = step.playingClip;
        input.playingTimeSeconds = step.playingTimeSeconds;
        input.vectorParameter = [&context](const std::string& name, Math::Vector3& value) {
            float xyz[3]{};
            if (!context.Vector(name.c_str(), xyz)) {
                return false;
            }
            value = Math::Vector3{xyz[0], xyz[1], xyz[2]};
            return true;
        };
        input.numberParameter = [&context](const std::string& name, double& value) {
            return context.Number(name.c_str(), value);
        };
        if (ae::Plugin::Physics() != nullptr) {
            input.raycast = [](const Math::Vector3& origin, const Math::Vector3& direction, const float range,
                               const std::uint32_t layerMask, ProbeHit& hit) {
                const float from[3] = {origin.x, origin.y, origin.z};
                const float along[3] = {direction.x, direction.y, direction.z};
                const std::optional<ae::PhysicsHit> found = ae::Raycast(from, along, range, layerMask);
                if (!found) {
                    return false;
                }
                hit.distance = found->distance;
                hit.point = Math::Vector3{found->point[0], found->point[1], found->point[2]};
                hit.normal = Math::Vector3{found->normal[0], found->normal[1], found->normal[2]};
                return true;
            };
        }
        const auto owner = ae::GraphLiveOwner(step);
        const PoseSearchReason reason = m_node->LastDecision().reason;
        // The editor first populates the SDK project index after plugins load. Recover on entering Play
        // or on a missing runtime database/router, without touching the steady-state search path.
        if (owner && (reason == PoseSearchReason::None || reason == PoseSearchReason::NoDatabase)) {
            const auto now = std::chrono::steady_clock::now();
            if (now >= m_nextProjectLookup) {
                m_nextProjectLookup = now + std::chrono::seconds(1);
                RefreshProjectDatabasesIfStale();
            }
        }
        m_liveTrace.BeforeStep(owner, *m_node);
        const std::optional<Playback> change = m_node->Step(input);
        m_liveTrace.AfterStep(*m_node);
        if (!change) {
            return false;
        }
        out.clip = change->clip;
        out.timeSeconds = change->timeSeconds;
        out.speed = change->speed;
        out.loop = change->loop ? 1 : 0;
        out.fadeSeconds = change->fadeSeconds;
        return true;
    }
    [[nodiscard]] std::string Explain() const override {
        return m_node->Explain();
    }

private:
    std::unique_ptr<PoseSearchNode> m_node;
    LivePoseTraceBinding m_liveTrace;
    std::chrono::steady_clock::time_point m_nextProjectLookup{};
};

/// A node names its database by id; the project's built databases are loaded on the first node that asks.
void EnsureDatabase(const ae::GraphNode& node) {
    std::string id;
    if (node.Text("database", id) && !id.empty()) {
        static_cast<void>(LoadProjectDatabaseIfMissing(id));
    }
    // A node with traversal rules needs the rule set.
    if (std::string rules; node.Text("traversal.rules", rules) && !rules.empty() && LoadedTraversals()->Find(rules) == nullptr) {
        static_cast<void>(LoadProjectDatabases());
    }
    // A node with an environment profile needs it.
    if (std::string profile; node.Text("environment.profile", profile) && !profile.empty() && LoadedEnvironments()->Find(profile) == nullptr) {
        static_cast<void>(LoadProjectDatabases());
    }
    // A node that follows a router needs the router, and then every database it can give.
    if (node.Text("router", id) && !id.empty()) {
        if (LoadedRouters()->Find(id) == nullptr) {
            static_cast<void>(LoadProjectDatabases());
        }
        std::vector<std::string> pending{id};
        std::set<std::string> seen;
        while (!pending.empty()) {
            const std::string current = std::move(pending.back());
            pending.pop_back();
            if (!seen.insert(current).second) {
                continue;
            }
            const std::shared_ptr<const Router> router = LoadedRouters()->Find(current);
            if (router == nullptr) {
                continue;
            }
            for (const RouterRoute& route : router->routes) {
                if (!route.database.empty()) {
                    static_cast<void>(LoadProjectDatabaseIfMissing(route.database));
                } else {
                    pending.push_back(route.router);
                }
            }
        }
    }
}

ae::GraphField ChoiceField(std::string name, std::string label, std::string tooltip, std::vector<std::string> choices) {
    ae::GraphField field;
    field.kind = ae::GraphField::Kind::Choice;
    field.name = std::move(name);
    field.label = std::move(label);
    field.tooltip = std::move(tooltip);
    field.choices = std::move(choices);
    return field;
}

ae::GraphField NumberField(std::string name, std::string label, std::string tooltip, const double minimum, const double maximum, const double value) {
    ae::GraphField field;
    field.kind = ae::GraphField::Kind::Number;
    field.name = std::move(name);
    field.label = std::move(label);
    field.tooltip = std::move(tooltip);
    field.minimum = minimum;
    field.maximum = maximum;
    field.defaultNumber = value;
    return field;
}

ae::GraphField TextField(std::string name, std::string label, std::string tooltip, std::string value) {
    ae::GraphField field;
    field.kind = ae::GraphField::Kind::Text;
    field.name = std::move(name);
    field.label = std::move(label);
    field.tooltip = std::move(tooltip);
    field.defaultText = std::move(value);
    return field;
}

class NodeType final : public ae::GraphNodeType {
public:
    [[nodiscard]] std::string Name() const override {
        return std::string(kPoseSearchNodeType);
    }
    /// Every setting an author usually sets (see `PoseSearchFields`); a setting the file holds that is not here, such as
    /// `bind.<channel>` or `category.<id>`, is shown by the editor as it is.
    [[nodiscard]] std::vector<ae::GraphField> Fields(const ae::GraphNode&) const override {
        if (LoadedDatabases()->Count() == 0U) {
            static_cast<void>(LoadProjectDatabases());
        }
        std::vector<ae::GraphField> fields;
        for (const SearchField& source : PoseSearchFields()) {
            const std::string name(source.name);
            const std::string label(source.label);
            const std::string tooltip(source.tooltip);
            switch (source.kind) {
            case SearchFieldKind::Number:
                fields.push_back(NumberField(name, label, tooltip, source.minimum, source.maximum, source.defaultNumber));
                fields.back().step = source.step;
                break;
            case SearchFieldKind::Switch: {
                ae::GraphField field;
                field.kind = ae::GraphField::Kind::Bool;
                field.name = name;
                field.label = label;
                field.tooltip = tooltip;
                field.defaultNumber = source.defaultNumber;
                fields.push_back(std::move(field));
                break;
            }
            case SearchFieldKind::Text:
                fields.push_back(TextField(name, label, tooltip, {}));
                break;
            case SearchFieldKind::Database:
                fields.push_back(ChoiceField(name, label, tooltip, LoadedDatabases()->Ids()));
                break;
            case SearchFieldKind::Router:
                fields.push_back(ChoiceField(name, label, tooltip, LoadedRouters()->Ids()));
                break;
            case SearchFieldKind::TraversalRules:
                fields.push_back(ChoiceField(name, label, tooltip, LoadedTraversals()->Ids()));
                break;
            case SearchFieldKind::EnvironmentProfile:
                fields.push_back(ChoiceField(name, label, tooltip, LoadedEnvironments()->Ids()));
                break;
            }
        }
        return fields;
    }
    [[nodiscard]] std::string Validate(const ae::GraphNode& node) const override {
        EnsureDatabase(node);
        if (std::string problem = ProfileProblem(node); !problem.empty()) {
            return problem;
        }
        return ValidatePoseSearchSettings(ReadSettings(node), *LoadedDatabases(), SearchSettings{}, LoadedRouters().get(), LoadedTraversals().get());
    }
    [[nodiscard]] std::unique_ptr<ae::GraphNodeInstance> Create(const ae::GraphNode& node) const override {
        EnsureDatabase(node);
        if (!ProfileProblem(node).empty()) {
            return nullptr;
        }
        std::unique_ptr<PoseSearchNode> made = CreatePoseSearchNode(ReadSettings(node), LoadedDatabases(), SearchSettings{}, LoadedRouters(), LoadedTraversals());
        if (!made) {
            return nullptr;
        }
        return std::make_unique<Instance>(std::move(made));
    }

};

RoleSettings ReadRoleSettings(const ae::GraphNode& node) {
    RoleSettings settings;
    static_cast<void>(node.Text("interaction.set", settings.set));
    if (std::string parameters; node.Text("interaction.parameters", parameters) && !parameters.empty()) {
        settings.parameters = std::move(parameters);
    }
    settings.driftSeconds = static_cast<float>(node.NumberOr("interaction.drift", settings.driftSeconds));
    settings.fadeSeconds = static_cast<float>(node.NumberOr("interaction.fade", settings.fadeSeconds));
    return settings;
}

class RoleInstance final : public ae::GraphNodeInstance {
public:
    explicit RoleInstance(RolePlayer player) : m_player(std::move(player)) {}
    [[nodiscard]] std::unique_ptr<ae::GraphNodeInstance> Clone() const override {
        return std::make_unique<RoleInstance>(m_player);
    }
    [[nodiscard]] bool Step(const ae::GraphContext& context, const AeGraphStep& step, AeGraphPlayback& out) override {
        RoleInput input;
        input.playing = step.playing != 0;
        input.playingClip = step.playingClip;
        input.playingTimeSeconds = step.playingTimeSeconds;
        input.numberParameter = [&context](const std::string& name, double& value) { return context.Number(name.c_str(), value); };
        const std::optional<Playback> change = m_player.Step(input);
        if (!change) {
            return false;
        }
        out.clip = change->clip;
        out.timeSeconds = change->timeSeconds;
        out.speed = change->speed;
        out.loop = change->loop ? 1 : 0;
        out.fadeSeconds = change->fadeSeconds;
        return true;
    }
    [[nodiscard]] std::string Explain() const override {
        return m_player.Explain();
    }

private:
    RolePlayer m_player;
};

/// The node that plays one role of an interaction while the game says the pair is on.
class RoleNodeType final : public ae::GraphNodeType {
public:
    [[nodiscard]] std::string Name() const override {
        return std::string(kInteractionRoleNodeType);
    }
    /// The only thing an author chooses is the interaction: its roles and its animation library are in it, and the role
    /// a character plays comes from the game at run time (the graph number `interaction.role`).
    [[nodiscard]] std::vector<ae::GraphField> Fields(const ae::GraphNode& node) const override {
        auto ids = ProjectInteractionVariantAssetIds();
        if (LoadedInteractions()->Count() == 0U && ids.empty()) {
            static_cast<void>(LoadProjectDatabases());
            ids = ProjectInteractionVariantAssetIds();
        }
        for (const auto& set : LoadedInteractions()->All()) {
            if (std::ranges::find(ids, set->id) == ids.end()) {
                ids.push_back(set->id);
            }
        }
        std::ranges::sort(ids);
        std::vector<ae::GraphField> fields{ChoiceField("interaction.set", "Interaction",
            "The Interaction asset this character plays a role of", std::move(ids))};
        std::string id;
        if (node.Text("interaction.set", id)) {
            if (const auto asset = FindProjectInteractionVariants(id)) {
                std::vector<std::string> variants;
                for (const auto& variant : asset->variants) {
                    variants.push_back(variant.pair.id);
                }
                if (variants.size() > 1U) {
                    fields.push_back(ChoiceField("interaction.variant", "Variant",
                                                 "Which ordinary or directed variant this node uses", std::move(variants)));
                }
            }
        }
        return fields;
    }
    [[nodiscard]] std::string Validate(const ae::GraphNode& node) const override {
        return Resolve(node).problem;
    }
    [[nodiscard]] std::unique_ptr<ae::GraphNodeInstance> Create(const ae::GraphNode& node) const override {
        const Resolved resolved = Resolve(node);
        if (!resolved.problem.empty()) {
            return nullptr;
        }
        RoleSettings settings = resolved.settings;
        settings.role = "interaction";
        if (resolved.directed) {
            ClipPicker pick = [set = resolved.directed, names = resolved.names, parameters = settings.parameters,
                               variant = resolved.directedVariant](const NumberByName& number, std::string& note) {
                return PickTakedownClip(*set, parameters, [&names](const std::string& id) { return ClipOfName(names, id); },
                                        number, note, variant);
            };
            return std::make_unique<RoleInstance>(RolePlayer(std::move(settings), std::move(pick)));
        }
        const std::shared_ptr<const InteractionSet> set = resolved.set;
        const std::vector<ClipName> names = resolved.names;
        const std::string parameters = settings.parameters;
        ClipPicker pick = [set, names, parameters](const NumberByName& number, std::string& note) {
            return PickInteractionClip(*set, parameters, [&names](const std::string& id) { return ClipOfName(names, id); }, number, note);
        };
        return std::make_unique<RoleInstance>(RolePlayer(std::move(settings), std::move(pick)));
    }

private:
    struct Resolved final {
        std::string problem;
        RoleSettings settings;
        std::shared_ptr<const InteractionSet> set;
        std::shared_ptr<const TakedownSet> directed;
        std::string directedVariant;
        std::vector<ClipName> names;
    };
    static Resolved Resolve(const ae::GraphNode& node) {
        Resolved resolved;
        resolved.settings = ReadRoleSettings(node);
        auto asset = FindProjectInteractionVariants(resolved.settings.set);
        if (!resolved.settings.set.empty() && !asset && LoadedInteractions()->Find(resolved.settings.set) == nullptr) {
            static_cast<void>(LoadProjectDatabases());
            asset = FindProjectInteractionVariants(resolved.settings.set);
        }
        if (asset) {
            std::string selection;
            static_cast<void>(node.Text("interaction.variant", selection));
            const auto* variant = FindInteractionGraphVariant(*asset, selection);
            if (variant == nullptr) {
                resolved.problem = selection.empty() ? "choose an Interaction variant" : "the selected Interaction variant could not be found";
                return resolved;
            }
            InteractionSet selected = variant->pair;
            selected.id = asset->id;
            selected.library = asset->library;
            if (variant->directed) {
                TakedownSet projection;
                if (!ProjectDirectedInteractions(*asset, projection)) {
                    resolved.problem = "the directed Interaction has no valid playback rows";
                    return resolved;
                }
                resolved.directed = std::make_shared<const TakedownSet>(std::move(projection));
                resolved.directedVariant = variant->pair.id;
                std::string custom;
                if (!node.Text("interaction.parameters", custom) || custom.empty()) {
                    // Keep the established session-number prefix unless the graph supplies a custom one.
                    resolved.settings.parameters = TakedownRoleSettings{}.parameters;
                }
            }
            resolved.set = std::make_shared<const InteractionSet>(std::move(selected));
        } else {
            resolved.set = LoadedInteractions()->Find(resolved.settings.set);
        }
        if (resolved.set != nullptr && !resolved.set->library.empty()) {
            resolved.names = ReadLibraryClipNames(resolved.set->library);
        }
        const auto clipOf = [&names = resolved.names](const std::string& id) { return ClipOfName(names, id); };
        if (asset) {
            InteractionLibrary single;
            resolved.problem = single.Set(*resolved.set);
            if (resolved.problem.empty()) resolved.problem = ValidateInteractionNode(resolved.settings, single, clipOf);
        } else {
            resolved.problem = ValidateInteractionNode(resolved.settings, *LoadedInteractions(), clipOf);
        }
        return resolved;
    }
};

TakedownRoleSettings ReadLegacyInteractionRoleSettings(const ae::GraphNode& node) {
    TakedownRoleSettings settings;
    static_cast<void>(node.Text("takedown.set", settings.set));
    if (std::string parameters; node.Text("takedown.parameters", parameters) && !parameters.empty()) {
        settings.parameters = std::move(parameters);
    }
    settings.driftSeconds = static_cast<float>(node.NumberOr("takedown.drift", settings.driftSeconds));
    settings.fadeSeconds = static_cast<float>(node.NumberOr("takedown.fade", settings.fadeSeconds));
    return settings;
}

/// Compatibility node for the legacy graph ID and its saved settings.
class LegacyInteractionRoleNodeType final : public ae::GraphNodeType {
public:
    [[nodiscard]] std::string Name() const override {
        return std::string(kTakedownRoleNodeType);
    }
    [[nodiscard]] bool OfferedInPalette() const noexcept override { return false; }
    /// The only thing an author chooses is the interaction: its rows, its sides and its animation library are in it, and the
    /// row and the side a character plays come from the game at run time (graph numbers).
    [[nodiscard]] std::vector<ae::GraphField> Fields(const ae::GraphNode&) const override {
        auto sets = ProjectDirectedSetIds();
        if (sets.empty()) {
            static_cast<void>(LoadProjectDatabases());
            sets = ProjectDirectedSetIds();
        }
        return {ChoiceField("takedown.set", "Interaction", "The directed Interaction bound to this saved node", std::move(sets))};
    }
    [[nodiscard]] std::string Validate(const ae::GraphNode& node) const override {
        const Resolved resolved = Resolve(node);
        return resolved.problem;
    }
    [[nodiscard]] std::unique_ptr<ae::GraphNodeInstance> Create(const ae::GraphNode& node) const override {
        const Resolved resolved = Resolve(node);
        if (!resolved.problem.empty()) {
            return nullptr;
        }
        RoleSettings settings;
        settings.set = resolved.settings.set;
        settings.role = "takedown";
        settings.parameters = resolved.settings.parameters;
        settings.driftSeconds = resolved.settings.driftSeconds;
        settings.fadeSeconds = resolved.settings.fadeSeconds;
        const std::shared_ptr<const TakedownSet> set = resolved.set;
        const std::vector<ClipName> names = resolved.names;
        const std::string parameters = settings.parameters;
        ClipPicker pick = [set, names, parameters](const NumberByName& number, std::string& note) {
            return PickTakedownClip(*set, parameters, [&names](const std::string& id) { return ClipOfName(names, id); }, number, note);
        };
        return std::make_unique<RoleInstance>(RolePlayer(std::move(settings), std::move(pick)));
    }

private:
    struct Resolved final {
        std::string problem;
        TakedownRoleSettings settings;
        std::shared_ptr<const TakedownSet> set;
        std::vector<ClipName> names;
    };
    static Resolved Resolve(const ae::GraphNode& node) {
        Resolved resolved;
        resolved.settings = ReadLegacyInteractionRoleSettings(node);
        resolved.set = FindProjectDirectedSet(resolved.settings.set);
        if (!resolved.settings.set.empty() && !resolved.set) {
            static_cast<void>(LoadProjectDatabases());
            resolved.set = FindProjectDirectedSet(resolved.settings.set);
        }
        if (resolved.set != nullptr && !resolved.set->library.empty()) {
            resolved.names = ReadLibraryClipNames(resolved.set->library);
        }
        const std::vector<ClipName>& names = resolved.names;
        TakedownLibrary selected;
        if (resolved.set) {
            resolved.problem = selected.Set(*resolved.set);
        }
        if (resolved.problem.empty()) {
            resolved.problem = ValidateTakedownNode(resolved.settings, selected, [&names](const std::string& id) { return ClipOfName(names, id); });
        }
        return resolved;
    }
};

} // namespace

std::shared_ptr<PoseDatabaseLibrary> LoadedDatabases() {
    static const std::shared_ptr<PoseDatabaseLibrary> library = std::make_shared<PoseDatabaseLibrary>();
    return library;
}

std::shared_ptr<RouterLibrary> LoadedRouters() {
    static const std::shared_ptr<RouterLibrary> library = std::make_shared<RouterLibrary>();
    return library;
}

std::shared_ptr<TraversalLibrary> LoadedTraversals() {
    static const std::shared_ptr<TraversalLibrary> library = std::make_shared<TraversalLibrary>();
    return library;
}

std::shared_ptr<EnvironmentLibrary> LoadedEnvironments() {
    static const std::shared_ptr<EnvironmentLibrary> library = std::make_shared<EnvironmentLibrary>();
    return library;
}

std::shared_ptr<InteractionLibrary> LoadedInteractions() {
    static const std::shared_ptr<InteractionLibrary> library = std::make_shared<InteractionLibrary>();
    return library;
}

std::shared_ptr<TakedownLibrary> LoadedLegacyInteractions() {
    static const std::shared_ptr<TakedownLibrary> library = std::make_shared<TakedownLibrary>();
    return library;
}

bool RegisterPoseSearchGraphNode() {
    return ae::RegisterGraphNodeType(std::make_shared<NodeType>()) &&
           ae::RegisterGraphNodeType(std::make_shared<RoleNodeType>()) &&
           ae::RegisterGraphNodeType(std::make_shared<LegacyInteractionRoleNodeType>());
}

} // namespace AE::PoseDrive
