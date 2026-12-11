// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include "ae_assets.h"
#include "ae_ui.h"
#include "ae_viewport.h"
#include "ae_windows.h"

#include "editor_asset_type_extension.h"
#include "prism/Icons.h"
#include "prism/Menu.h"

#include <atomic>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace AE::PluginServices {

/// The service tables; each lives for the whole run.
[[nodiscard]] const AeAssetsService* AssetsServiceTable() noexcept;

[[nodiscard]] const AeUiService* UiServiceTable() noexcept;
[[nodiscard]] const AeWindowsService* WindowsServiceTable() noexcept;
[[nodiscard]] const AeViewportService* ViewportServiceTable() noexcept;

/// Cleared when a plugin unloads: a callback of the plugin that outlives it (a menu item, a window) checks it first.
using Alive = std::shared_ptr<std::atomic<bool>>;

/// The kind of a widget a service other than ae.ui.v1 made: it can be a child but takes no children.
inline constexpr AeWidgetKind kExternalWidgetKind = 1000;
/// Gives the calling plugin a handle to a widget the editor made for it (a viewport).
[[nodiscard]] AeWidget AdoptWidget(const AeHost* host, prism::Ref<prism::Widget> widget, AeWidgetKind kind);
/// The flag that goes false when the calling plugin unloads (null when the host is not a plugin's).
[[nodiscard]] Alive PluginAlive(const AeHost* host);

/// Retires studio worlds whose widget disappeared or whose owning plugin unloaded, even when not drawn.
void PrunePluginViews(Editor::Editor& editor);

/// Renders the plugin views under `root` (null: all) of window `window` and appends their images.
void CollectPluginViews(Editor::Editor& editor, Editor::EditorHost& host, int window, const prism::Widget* root,
                        std::vector<Editor::EditorHost::ViewImage>& views);

/// An icon by the name plugins use ("save", "play", ...); None for an unknown name.
[[nodiscard]] prism::Icon IconNamed(const std::string& name);
/// Plugin menu items as editor menu items. Their actions do nothing once `alive` is cleared.
[[nodiscard]] std::vector<prism::MenuItem> ToMenu(const AeUiMenuItem* items, std::uint32_t count, const Alive& alive);

/// What an Entity Editor gets from the plugin that registered entity sessions: the session, after the plugin heard of
/// it. Null when that plugin is not loaded (or registered none).
[[nodiscard]] std::shared_ptr<Editor::IEntityEditorSession> MakePluginEntitySession(std::string_view pluginId,
                                                                                    const std::filesystem::path& entity,
                                                                                    Editor::EditorHost* host);

/// Opens windows the plugins asked for; registered with the editor's window hosts.
void RegisterPluginWindowHost();
void UnregisterPluginWindowHost();

/// The thread that bound the editor (the UI thread); a default id while none is bound.
[[nodiscard]] std::thread::id BoundUiThread() noexcept;

} // namespace AE::PluginServices
