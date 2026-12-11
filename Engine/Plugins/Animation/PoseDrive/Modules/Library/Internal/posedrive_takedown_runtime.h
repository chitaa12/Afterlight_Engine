// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

namespace AE::PoseDrive {

/// Registers PoseDrive's Interaction commands under "ae.posedrive.interaction." and keeps the old prefix as an alias.
/// Also registers the per-frame Interaction update. Returns false, and registers
/// nothing, when the host lacks a service this needs (`ae.character.v1`, `ae.update.v1` or `ae.commands.v1`) or the plugin
/// lacks its capability: the rest of PoseDrive works without it.
bool RegisterInteractionRuntime();

/// Interrupts nothing (the host removes the plugin's updates and commands on unload) but drops what the runtime holds.
void ShutdownInteractionRuntime();

} // namespace AE::PoseDrive
