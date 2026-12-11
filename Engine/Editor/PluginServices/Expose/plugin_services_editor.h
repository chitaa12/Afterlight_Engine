// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include "ae_ui.h"
#include "plugin_service_registry.h"
#include "prism/Widget.h"

#include <cstdint>

namespace AE::Editor {
class Editor;
} // namespace AE::Editor

namespace AE::PluginServices {

/// Registers the editor's services (assets, ...) into `registry`. Call before plugins load. False when one of them
/// is registered already (nothing is left half registered).
[[nodiscard]] bool RegisterEditorPluginServices(Plugins::PluginServiceRegistry& registry);
void UnregisterEditorPluginServices(Plugins::PluginServiceRegistry& registry);

/// The editor the services act on (the project's files, the active services). Bound once the editor exists and
/// unbound before it goes; a service that needs it answers "nothing" while none is bound. UI thread only.
void BindEditor(Editor::Editor* editor) noexcept;
[[nodiscard]] Editor::Editor* BoundEditor() noexcept;

/// Sample armed captures immediately before the editor presents the post-simulation frame.
void CapturePluginReplayFrame(Editor::Editor& editor, std::uint64_t renderedFrame, double timeSeconds);

/// The widget behind a handle a plugin made through "ae.ui.v1" (null once it was released or its plugin unloaded).
/// The editor puts a plugin's panels in its windows with it. UI thread only.
[[nodiscard]] prism::Ref<prism::Widget> WidgetOfHandle(AeWidget handle);

} // namespace AE::PluginServices
