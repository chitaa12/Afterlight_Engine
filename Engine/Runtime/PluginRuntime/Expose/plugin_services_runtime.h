// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include "plugin_service_registry.h"

#include <string>
#include <vector>

namespace AE::Scene {
class IEntityManager;
class ISceneGraph;
} // namespace AE::Scene

namespace AE::Physics {
class IRaycastSystem;
} // namespace AE::Physics

namespace AE::Asset {
class IAssetDatabase;
class IProjectFileIndex;
} // namespace AE::Asset

namespace AE::PluginRuntime {

/// Registers the runtime's services (animation graph nodes, animation clips, the project, physics queries) into `registry`. Call before plugins load. False when
/// one of them is registered already (nothing is left half registered).
[[nodiscard]] bool RegisterRuntimePluginServices(Plugins::PluginServiceRegistry& registry);
void UnregisterRuntimePluginServices(Plugins::PluginServiceRegistry& registry);

/// Says which project `ae.project.v1` answers for (the engine's file index and asset database; both must outlive every
/// plugin). File enumeration primes an uninitialized index when no editor has refreshed it yet.
/// Without a bound project, queries find nothing.
void BindProject(Asset::IProjectFileIndex* index, const Asset::IAssetDatabase* database);
/// Lets go of the project if `index` is the one bound.
void UnbindProject(const Asset::IProjectFileIndex* index);

/// Says which world `ae.physics.v1` answers for (the engine's entity manager and raycast system; both must outlive every
/// plugin). Without one, its queries find nothing.
void BindPhysics(Scene::IEntityManager* entities, const Physics::IRaycastSystem* raycast);
/// Lets go of the world if `entities` is the one bound.
void UnbindPhysics(const Scene::IEntityManager* entities);

/// Calls every callback plugins registered with `ae.update.v1`, once. The engine calls it once per rendered frame while the
/// simulation runs, before the frame's animation is evaluated. A delta that is not finite or is negative runs nothing.
void RunPluginUpdates(float deltaSeconds);

/// What a plugin command answered (see ae_commands.h).
struct CommandResult final {
    /// The command ran and answered; `answer` is its JSON text. False: `error` says why (no such command, the command
    /// failed, or the text was too large).
    bool ok = false;
    std::string answer;
    std::string error;
};
/// Calls the command a plugin registered with `ae.commands.v1`, with `argumentsJson` (a JSON object as text). On the thread
/// that runs gameplay. This is how game code, scripts and blueprints reach what a plugin offers.
[[nodiscard]] CommandResult InvokePluginCommand(const std::string& name, const std::string& argumentsJson);
/// The names of the commands plugins offer now, in order.
[[nodiscard]] std::vector<std::string> PluginCommandNames();

/// Says which world `ae.character.v1` acts on (the engine's entity manager and scene graph; both must outlive every
/// plugin). Without one, its calls find no character.
void BindCharacters(Scene::IEntityManager* entities, Scene::ISceneGraph* sceneGraph);
/// Lets go of the world if `entities` is the one bound.
void UnbindCharacters(const Scene::IEntityManager* entities);

} // namespace AE::PluginRuntime
