// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include "editor_host.h"
#include "prism/Icons.h"
#include "prism/Widget.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace AE::Editor {

class Editor;
class EditorHost;

/// What a plugin supplies for an asset type the editor lists but does not itself edit: how to make a fresh asset and
/// how to open one in the plugin's editor. The Asset Table's "Add" menu, its "Open" actions and a double click go
/// through these, so EditorCore never links the plugin.
struct EditorAssetTypeExtension final {
    /// The file extension with its dot, lower case (".asset" + AssetKind).
    std::string extension;
    /// Envelope AssetKind; zero denotes a non-envelope extension-only type.
    std::uint32_t assetKind = 0U;
    /// The name the Add menu and the type column show ("Pose Database").
    std::string label;
    /// The Add menu submenu the entry goes under ("Animation").
    std::string addGroup;
    /// Writes a new, valid asset at `absolutePath`; false when it could not.
    std::function<bool(const std::filesystem::path& absolutePath)> create;
    /// Opens `absolutePath` in the plugin's editor; false when it could not.
    std::function<bool(const std::filesystem::path& absolutePath)> open;
    /// Still readable and openable for compatibility; never offered for creation in the Asset Table.
    bool hideFromAdd = false;
};

/// A plugin's editor windows. The editor shell calls it once a frame: `Sync` before the frame begins (open, close and
/// refresh windows), `Render` after it begins (present them), and `Shutdown` when the editor closes.
class IEditorAssetWindowHost {
public:
    virtual ~IEditorAssetWindowHost() = default;
    virtual void Sync(Editor& editor, EditorHost& host) = 0;
    virtual void Render(Editor& editor, EditorHost& host) = 0;
    virtual void Shutdown(Editor& editor, EditorHost& host) = 0;
};

/// One tab a plugin adds to an Entity Editor's tab row (a Pose Database, say). Selecting its tab swaps the editor's
/// workspace for `Root()`; the entity's own tab swaps it back. All calls come on the editor's UI thread, inside the
/// Entity Editor's window.
class IEntityWorkspace {
public:
    virtual ~IEntityWorkspace() = default;
    /// What tells this workspace from the others (the asset's path).
    [[nodiscard]] virtual std::string Id() const = 0;
    [[nodiscard]] virtual std::string Name() const = 0;
    [[nodiscard]] virtual prism::Icon TabIcon() const = 0;
    [[nodiscard]] virtual bool Dirty() const = 0;
    [[nodiscard]] virtual prism::Ref<prism::Widget> Root() = 0;
    /// Once a frame while the entity editor is open, shown or not.
    virtual void Update(int window, bool shown) = 0;
    /// Appends the 3D views the workspace draws; called only while it is shown.
    virtual void CollectViews(int window, std::vector<EditorHost::ViewImage>& views) = 0;
    virtual void Save() = 0;
    /// Asks to close; the workspace may ask the user first. It is gone once `Closed()`.
    virtual void RequestClose() = 0;
    [[nodiscard]] virtual bool Closed() const = 0;
};

/// What a plugin adds to one open Entity Editor: a widget beside the entity's tab, and the workspaces that become tabs.
class IEntityEditorSession {
public:
    virtual ~IEntityEditorSession() = default;
    /// A widget placed in the tab row after the entity's tab (null for none).
    [[nodiscard]] virtual prism::Ref<prism::Widget> SlotWidget() = 0;
    /// The open workspaces, in tab order.
    [[nodiscard]] virtual std::vector<std::shared_ptr<IEntityWorkspace>> Workspaces() = 0;
    /// A workspace to switch to now (one just opened), or null.
    [[nodiscard]] virtual std::shared_ptr<IEntityWorkspace> TakeActivation() = 0;
};

using EntityEditorSessionFactory = std::function<std::shared_ptr<IEntityEditorSession>(
    Editor& editor, EditorHost& host, const std::filesystem::path& entityAsset)>;

/// The asset types plugins have registered. Thread-safe.
class EditorAssetTypeRegistry final {
public:
    /// False when the extension is empty, not dotted lower case, or already registered.
    [[nodiscard]] bool Register(EditorAssetTypeExtension extension);
    /// Removes the extension's entry; false when there is none.
    bool Unregister(const std::string& extension, std::uint32_t assetKind = 0U);
    /// A copy of the entry, or an entry with an empty extension when none is registered.
    [[nodiscard]] EditorAssetTypeExtension Find(const std::string& extension, std::uint32_t assetKind = 0U) const;
    /// All entries, in registration order.
    [[nodiscard]] std::vector<EditorAssetTypeExtension> List() const;
    [[nodiscard]] std::vector<EditorAssetTypeExtension> ListCreatable() const;
    [[nodiscard]] std::size_t Count() const;

    /// Adds a window host; false for a null one or one that is already added.
    [[nodiscard]] bool RegisterWindowHost(std::shared_ptr<IEditorAssetWindowHost> host);
    bool UnregisterWindowHost(const IEditorAssetWindowHost* host);
    /// The hosts, in registration order (copied, so a host may unregister itself while it is called).
    [[nodiscard]] std::vector<std::shared_ptr<IEditorAssetWindowHost>> WindowHosts() const;

    /// Entity Editor sessions: `key` tells the registration (a plugin passes its own address). False for an empty
    /// factory or a key already registered.
    [[nodiscard]] bool RegisterEntitySessions(const void* key, EntityEditorSessionFactory factory);
    bool UnregisterEntitySessions(const void* key);
    /// A session from every registered factory, for the entity asset being opened.
    [[nodiscard]] std::vector<std::shared_ptr<IEntityEditorSession>> MakeEntitySessions(
        Editor& editor, EditorHost& host, const std::filesystem::path& entityAsset) const;

private:
    mutable std::mutex m_mutex;
    std::vector<std::pair<const void*, EntityEditorSessionFactory>> m_sessionFactories;
    std::vector<EditorAssetTypeExtension> m_entries;
    std::vector<std::shared_ptr<IEditorAssetWindowHost>> m_hosts;
};

/// The registry the editor consults.
[[nodiscard]] EditorAssetTypeRegistry& EditorAssetTypes();

} // namespace AE::Editor
