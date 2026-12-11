// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "posedrive_takedown_runtime.h"

#include "ae_plugin.hpp"
#include "posedrive_character_world.h"
#include "posedrive_graph_node.h"
#include "posedrive_library_clips.h"
#include "posedrive_runtime_databases.h"
#include "posedrive_takedown_commands.h"

#include <map>
#include <memory>
#include <string>
#include <vector>

namespace AE::PoseDrive {

namespace {

constexpr const char* kInteractionCommandPrefix = "ae.posedrive.interaction.";
constexpr const char* kLegacyCommandPrefix = "ae.posedrive.takedown.";

struct Runtime final {
    std::shared_ptr<AeCharacterWorld> world = std::make_shared<AeCharacterWorld>();
    std::shared_ptr<TakedownSessions> sessions;
    std::unique_ptr<TakedownCommands> commands;
    /// The clips of the library the last start named: the lengths are asked for them right after.
    std::vector<ClipName> names;
    std::map<std::uint64_t, double> durations;
    std::uint64_t updateHandle = 0U;
    std::vector<std::string> registered;
};

std::unique_ptr<Runtime>& Instance() {
    static std::unique_ptr<Runtime> runtime;
    return runtime;
}

bool ClipLength(Runtime& runtime, const std::string& clipId, double& seconds) {
    const std::uint64_t guid = ClipOfName(runtime.names, clipId);
    if (guid == 0U) {
        return false;
    }
    if (const auto cached = runtime.durations.find(guid); cached != runtime.durations.end()) {
        seconds = cached->second;
        return true;
    }
    const std::string path = ae::ResolveGuid(guid);
    if (path.empty()) {
        return false;
    }
    const ae::Clip clip = ae::Clip::Load(path);
    if (!clip || !(clip.Duration() > 0.0)) {
        return false;
    }
    runtime.durations[guid] = clip.Duration();
    seconds = clip.Duration();
    return true;
}

std::string Prepare(Runtime& runtime, const std::string& set, const std::string& given, const std::string& attacker, const std::string& victim) {
    std::string library = given;
    if (library.empty()) {
        // The shared animation library named by the Interaction asset.
        const std::shared_ptr<const TakedownSet> found = FindProjectDirectedSet(set);
        if (found == nullptr) {
            return "the interaction \"" + set + "\" is not in the project";
        }
        library = found->library;
        if (library.empty()) {
            return "the interaction \"" + set + "\" has no animation library: choose one in its editor, or give \"library\"";
        }
    }
    std::string problem;
    std::vector<ClipName> names = ReadLibraryClipNames(library, &problem);
    if (names.empty()) {
        return problem.empty() ? "the animation library has no clips" : problem;
    }
    runtime.durations.clear();
    runtime.world->BindClips(attacker, names);
    runtime.world->BindClips(victim, names);
    runtime.names = std::move(names);
    return {};
}

} // namespace

bool RegisterInteractionRuntime() {
    if (Instance() != nullptr) {
        return true;
    }
    if (ae::Plugin::Character() == nullptr || ae::Plugin::Update() == nullptr || ae::Plugin::Commands() == nullptr) {
        ae::Plugin::Log(AE_LOG_INFO, "PoseDrive", "Interactions need ae.character.v1, ae.update.v1 and ae.commands.v1; this host lacks one.");
        return false;
    }
    auto runtime = std::make_unique<Runtime>();
    Runtime* raw = runtime.get();
    SessionDependencies deps;
    deps.findSet = FindProjectDirectedSet;
    deps.clipDuration = [raw](const std::string& clipId, double& seconds) { return ClipLength(*raw, clipId, seconds); };
    deps.world = runtime->world;
    runtime->sessions = std::make_shared<TakedownSessions>(deps);
    runtime->commands = std::make_unique<TakedownCommands>(
        runtime->sessions, [raw](const std::string& set, const std::string& library, const std::string& attacker, const std::string& victim) {
            return Prepare(*raw, set, library, attacker, victim);
        });
    runtime->updateHandle = ae::RegisterUpdate([raw](const float delta) {
        raw->sessions->Update(static_cast<double>(delta));
        for (const std::string& notice : raw->sessions->TakeNotices()) {
            ae::Plugin::Log(AE_LOG_WARNING, "PoseDrive", notice);
        }
    });
    if (runtime->updateHandle == 0U) {
        ae::Plugin::Log(AE_LOG_WARNING, "PoseDrive", "Interactions could not register their update (the plugin lacks ae.runtime.update?).");
        return false;
    }
    std::size_t count = 0U;
    const char* const* names = TakedownCommands::Names(count);
    for (std::size_t i = 0U; i < count; ++i) {
        const std::string command = names[i];
        for (const bool legacy : {false, true}) {
            const std::string qualified = (legacy ? kLegacyCommandPrefix : kInteractionCommandPrefix) + command;
            if (!ae::RegisterCommand(qualified, [raw, command, legacy](const std::string& args) {
                    return legacy ? raw->commands->Run(command, args) : raw->commands->RunInteraction(command, args);
                })) {
                ae::Plugin::Log(AE_LOG_WARNING, "PoseDrive", "The interaction command \"" + qualified + "\" could not be registered.");
                for (const std::string& done : runtime->registered) {
                    static_cast<void>(ae::UnregisterCommand(done));
                }
                static_cast<void>(ae::UnregisterUpdate(runtime->updateHandle));
                return false;
            }
            runtime->registered.push_back(qualified);
        }
    }
    Instance() = std::move(runtime);
    ae::Plugin::Log(AE_LOG_INFO, "PoseDrive", "Interaction commands are available.");
    return true;
}

void ShutdownInteractionRuntime() {
    if (Instance() == nullptr) {
        return;
    }
    for (const std::string& name : Instance()->registered) {
        static_cast<void>(ae::UnregisterCommand(name));
    }
    static_cast<void>(ae::UnregisterUpdate(Instance()->updateHandle));
    Instance().reset();
}

} // namespace AE::PoseDrive
