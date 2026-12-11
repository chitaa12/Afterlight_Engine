// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "ae_plugin.hpp"
#include "posedrive_api.h"
#include "posedrive_editor.h"
#include "posedrive_graph_node.h"
#include "posedrive_runtime_databases.h"
#include "posedrive_takedown_runtime.h"

namespace {

const char* const kCapabilities[] = {"ae.runtime.graph", "ae.runtime.animation", "ae.project.read", "ae.editor.assets",
                                     "ae.editor.ui",     "ae.editor.windows",    "ae.editor.viewport",   "ae.physics.query", "ae.character.control",
                                     "ae.runtime.update", "ae.runtime.commands", "ae.ragdoll.control"};

int Initialize() {
    if (!AE::PoseDrive::RegisterPoseSearchGraphNode()) {
        ae::Plugin::Log(AE_LOG_ERROR, "PoseDrive", "The Pose Search graph node could not be registered.");
        return 1;
    }
    // The databases the project has built; later ones are found when a node asks for them.
    static_cast<void>(AE::PoseDrive::LoadProjectDatabases());
    // The Interaction commands and their per-frame update: only where the host offers the services they stand on.
    static_cast<void>(AE::PoseDrive::RegisterInteractionRuntime());
    // The editor's part: only where there is an editor (a game has no asset service to register with).
    if (ae::Plugin::Assets() != nullptr && !AE::PoseDrive::RegisterEditor()) {
        ae::Plugin::Log(AE_LOG_WARNING, "PoseDrive", "The Pose Database editor could not be registered.");
    }
    ae::Plugin::Log(AE_LOG_INFO, "PoseDrive", "PoseDrive loaded.");
    return 0;
}

void Shutdown() {
    AE::PoseDrive::ShutdownInteractionRuntime();
    AE::PoseDrive::ShutdownEditor();
    AE::PoseDrive::UnloadProjectDatabases();
    // A build's thread runs this library's code: none may be left when it unmaps.
    AE::PoseDrive::Api::WaitForBuilds();
}

} // namespace

AE_DEFINE_PLUGIN("ae.posedrive", "PoseDrive", 0U, 1U, 0U, kCapabilities, Initialize, Shutdown)
