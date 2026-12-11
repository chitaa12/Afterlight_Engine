// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "plugin_services_internal.h"

#include "editor_asset_type_extension.h"
#include "editor_chrome.h"
#include "plugin_host_context.h"
#include "plugin_services_editor.h"
#include "prism/Containers.h"
#include "prism/Controls.h"

#include <algorithm>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace AE::PluginServices {

namespace {

constexpr int kDefaultWidth = 1100;
constexpr int kDefaultHeight = 720;
/// Menu entries added through the plugin host carry an owner id from here up, apart from the editor's own.
constexpr int kMenuOwnerBase = 0x50000000;

bool OnUiThread() noexcept {
    const std::thread::id bound = BoundUiThread();
    return bound == std::thread::id{} || bound == std::this_thread::get_id();
}

std::string Safe(const char* text) {
    return text != nullptr ? std::string(text) : std::string();
}

/// What one plugin has made through this service.
struct PluginWin final {
    Alive alive = std::make_shared<std::atomic<bool>>(true);
    int menuOwner = 0;
    bool sessionsRegistered = false;
    std::string id;
    AeEntitySessionDesc sessions{};
};

std::unordered_map<Plugins::PluginHostContext*, std::shared_ptr<PluginWin>>& PluginStates() {
    static std::unordered_map<Plugins::PluginHostContext*, std::shared_ptr<PluginWin>> plugins;
    return plugins;
}

std::uint64_t g_nextId = 1U;
int g_nextOwner = kMenuOwnerBase;

// ---------------------------------------------------------------- windows

struct WindowRec final {
    AeWindow id = 0U;
    Alive alive;
    std::string title;
    std::string tabName;
    prism::Icon icon = prism::Icon::None;
    int width = kDefaultWidth;
    int height = kDefaultHeight;
    prism::Ref<prism::Widget> body;
    prism::Ref<prism::Widget> toolbar;
    std::vector<prism::MenuItem> menus;
    void (*onFrame)(void*) = nullptr;
    void (*onCloseRequested)(void*) = nullptr;
    void* user = nullptr;
    int os = 0;
    bool closeNow = false;
    bool focusRequested = false;
    bool dirty = false;
    std::shared_ptr<Editor::DocumentTab> tab;

    [[nodiscard]] bool Live() const noexcept {
        return alive->load();
    }
};

std::vector<std::shared_ptr<WindowRec>>& Windows() {
    static std::vector<std::shared_ptr<WindowRec>> windows;
    return windows;
}

std::shared_ptr<WindowRec> FindWindow(const Plugins::PluginHostContext* /*context*/, const Alive& alive, const AeWindow id) {
    for (const auto& window : Windows()) {
        if (window->id == id && window->alive == alive) {
            return window;
        }
    }
    return nullptr;
}

void AskToClose(WindowRec& window) {
    if (!window.Live()) {
        return;
    }
    if (window.onCloseRequested != nullptr) {
        window.onCloseRequested(window.user);
    } else {
        window.closeNow = true;
    }
}

prism::Ref<prism::Widget> BuildWindowRoot(const std::shared_ptr<WindowRec>& window) {
    window->tab = std::make_shared<Editor::DocumentTab>();
    window->tab->setFallbackIcon(window->icon);
    window->tab->setName(window->tabName.empty() ? window->title : window->tabName);
    window->tab->setDirty(window->dirty);

    Editor::EditorHeaderDesc header;
    header.documentTab = window->tab;
    header.toolbarRow = window->toolbar;
    const std::weak_ptr<WindowRec> weak = window;
    header.onClose = [weak] {
        if (const auto strong = weak.lock()) {
            AskToClose(*strong);
        }
    };
    for (const prism::MenuItem& menu : window->menus) {
        const std::string title = menu.label;
        header.menus.push_back({title, [weak, title] {
            if (const auto strong = weak.lock()) {
                for (const prism::MenuItem& entry : strong->menus) {
                    if (entry.label == title) {
                        return entry.sub;
                    }
                }
            }
            return std::vector<prism::MenuItem>{};
        }});
    }

    auto content = prism::vbox();
    content->add(Editor::BuildEditorHeader(std::move(header)));
    content->add(window->body, prism::Slot{1.0F});
    auto frame = prism::make<prism::Border>();
    frame->setBackground(prism::ThemeColor(&prism::Theme::window));
    frame->setBorder(prism::ThemeColor(&prism::Theme::border), prism::Margin(1.0F));
    frame->setChild(content);
    return frame;
}

/// Opens, follows and closes the windows plugins asked for.
class PluginWindowHost final : public Editor::IEditorAssetWindowHost {
public:
    void Sync(Editor::Editor&, Editor::EditorHost& host) override {
        // A callback may ask for more windows: walk a copy.
        const std::vector<std::shared_ptr<WindowRec>> windows = Windows();
        for (const auto& window : windows) {
            if (!window->Live() || window->closeNow) {
                if (window->os != 0) {
                    host.CloseWindow(window->os);
                    window->os = 0;
                }
                std::erase(Windows(), window);
                continue;
            }
            if (!host.IsReady()) {
                continue;
            }
            if (window->focusRequested && window->os != 0) {
                window->focusRequested = false;
                host.FocusWindow(window->os);
            }
            if (window->os == 0) {
                window->os = host.OpenWindow(BuildWindowRoot(window), window->title, window->width, window->height);
                if (window->os == 0) {
                    window->closeNow = true;
                    continue;
                }
                host.FocusWindow(window->os);
            }
            if (host.WindowCloseRequested(window->os)) {
                host.ClearCloseRequest(window->os);
                host.App().runInWindow(window->os, [window] { AskToClose(*window); });
            }
            if (window->Live() && !window->closeNow && window->onFrame != nullptr) {
                host.App().runInWindow(window->os, [window] {
                    if (window->Live()) {
                        window->onFrame(window->user);
                    }
                });
            }
        }
    }

    void Render(Editor::Editor& editor, Editor::EditorHost& host) override {
        // Retire orphaned preview worlds even with no presentable plugin window.
        PrunePluginViews(editor);
        for (const auto& window : Windows()) {
            if (window->os != 0 && window->Live()) {
                host.RenderWindowWithViews(window->os, [&](auto& views) {
                    CollectPluginViews(editor, host, window->os, window->body.get(), views);
                });
            }
        }
    }

    void Shutdown(Editor::Editor&, Editor::EditorHost& host) override {
        for (const auto& window : Windows()) {
            if (window->os != 0) {
                host.CloseWindow(window->os);
                window->os = 0;
            }
        }
        Windows().clear();
    }
};

std::shared_ptr<PluginWindowHost> g_windowHost;

// ---------------------------------------------------------------- entity sessions

class PluginWorkspace final : public Editor::IEntityWorkspace {
public:
    PluginWorkspace(AeWorkspace id, Alive alive, Editor::EditorHost* host, const AeWorkspaceDesc& desc)
        : m_handle(id), m_alive(std::move(alive)), m_host(host), m_id(Safe(desc.id)), m_name(Safe(desc.name)),
          m_icon(IconNamed(Safe(desc.icon))), m_body(WidgetOfHandle(desc.body)), m_onFrame(desc.onFrame),
          m_onSave(desc.onSave), m_onClose(desc.onCloseRequested), m_user(desc.user) {}

    [[nodiscard]] AeWorkspace Handle() const noexcept {
        return m_handle;
    }
    void SetDirty(const bool dirty) noexcept {
        m_dirty = dirty;
    }
    void Close() noexcept {
        m_closed = true;
    }

    [[nodiscard]] std::string Id() const override {
        return m_id;
    }
    [[nodiscard]] std::string Name() const override {
        return m_name;
    }
    [[nodiscard]] prism::Icon TabIcon() const override {
        return m_icon == prism::Icon::None ? prism::Icon::Dot : m_icon;
    }
    [[nodiscard]] bool Dirty() const override {
        return m_dirty;
    }
    [[nodiscard]] prism::Ref<prism::Widget> Root() override {
        return m_body;
    }
    void Update(const int, const bool shown) override {
        if (Live() && m_onFrame != nullptr) {
            m_onFrame(m_user, shown ? 1 : 0);
        }
    }
    void CollectViews(const int window, std::vector<Editor::EditorHost::ViewImage>& views) override {
        Editor::Editor* const editor = BoundEditor();
        if (editor != nullptr && m_host != nullptr && Live() && m_body) {
            CollectPluginViews(*editor, *m_host, window, m_body.get(), views);
        }
    }
    void Save() override {
        if (Live() && m_onSave != nullptr) {
            m_onSave(m_user);
        }
    }
    void RequestClose() override {
        if (!Live()) {
            return;
        }
        if (m_onClose != nullptr) {
            m_onClose(m_user);
        } else {
            m_closed = true;
        }
    }
    [[nodiscard]] bool Closed() const override {
        return m_closed || !m_alive->load();
    }

private:
    [[nodiscard]] bool Live() const noexcept {
        return m_alive->load() && !m_closed;
    }

    AeWorkspace m_handle;
    Alive m_alive;
    Editor::EditorHost* m_host;
    std::string m_id;
    std::string m_name;
    prism::Icon m_icon;
    prism::Ref<prism::Widget> m_body;
    void (*m_onFrame)(void*, int32_t);
    void (*m_onSave)(void*);
    void (*m_onClose)(void*);
    void* m_user;
    bool m_dirty = false;
    bool m_closed = false;
};

class PluginEntitySession final : public Editor::IEntityEditorSession {
public:
    PluginEntitySession(AeEntitySession id, Alive alive, Editor::EditorHost* host, const AeEntitySessionDesc& desc)
        : m_handle(id), m_alive(std::move(alive)), m_host(host), m_onClosed(desc.onClosed), m_user(desc.user) {}
    ~PluginEntitySession() override;

    [[nodiscard]] AeEntitySession Handle() const noexcept {
        return m_handle;
    }
    [[nodiscard]] const Alive& Owner() const noexcept {
        return m_alive;
    }
    void SetSlot(prism::Ref<prism::Widget> widget) {
        m_slot = std::move(widget);
    }
    std::shared_ptr<PluginWorkspace> Add(const AeWorkspaceDesc& desc, const AeWorkspace id) {
        for (const auto& workspace : m_workspaces) {
            if (workspace->Id() == Safe(desc.id) && !workspace->Closed()) {
                m_activation = workspace;
                return workspace;
            }
        }
        auto workspace = std::make_shared<PluginWorkspace>(id, m_alive, m_host, desc);
        m_workspaces.push_back(workspace);
        m_activation = workspace;
        return workspace;
    }

    [[nodiscard]] prism::Ref<prism::Widget> SlotWidget() override {
        return m_slot;
    }
    [[nodiscard]] std::vector<std::shared_ptr<Editor::IEntityWorkspace>> Workspaces() override {
        std::erase_if(m_workspaces, [](const std::shared_ptr<PluginWorkspace>& workspace) { return workspace->Closed(); });
        return {m_workspaces.begin(), m_workspaces.end()};
    }
    [[nodiscard]] std::shared_ptr<Editor::IEntityWorkspace> TakeActivation() override {
        return std::exchange(m_activation, nullptr);
    }

private:
    AeEntitySession m_handle;
    Alive m_alive;
    Editor::EditorHost* m_host;
    void (*m_onClosed)(void*, AeEntitySession);
    void* m_user;
    prism::Ref<prism::Widget> m_slot;
    std::vector<std::shared_ptr<PluginWorkspace>> m_workspaces;
    std::shared_ptr<PluginWorkspace> m_activation;
};

std::unordered_map<AeEntitySession, std::weak_ptr<PluginEntitySession>>& Sessions() {
    static std::unordered_map<AeEntitySession, std::weak_ptr<PluginEntitySession>> sessions;
    return sessions;
}

std::unordered_map<AeWorkspace, std::weak_ptr<PluginWorkspace>>& Workspaces() {
    static std::unordered_map<AeWorkspace, std::weak_ptr<PluginWorkspace>> workspaces;
    return workspaces;
}

PluginEntitySession::~PluginEntitySession() {
    Sessions().erase(m_handle);
    if (m_alive->load() && m_onClosed != nullptr) {
        m_onClosed(m_user, m_handle);
    }
}

// ---------------------------------------------------------------- the service

std::shared_ptr<PluginWin> PluginOf(const AeHost* host, Plugins::PluginHostContext*& context) {
    context = Plugins::PluginHostContext::From(host);
    if (context == nullptr || context->IsShuttingDown() || !context->HasCapability(AE_CAPABILITY_EDITOR_WINDOWS)) {
        return nullptr;
    }
    auto& plugins = PluginStates();
    if (const auto found = plugins.find(context); found != plugins.end()) {
        return found->second;
    }
    auto plugin = std::make_shared<PluginWin>();
    plugin->menuOwner = g_nextOwner++;
    plugin->id = context->PluginId();
    Plugins::PluginHostContext* const key = context;
    key->OnUnload([key, plugin] {
        plugin->alive->store(false);
        prism::MenuExtensions::global().remove(plugin->menuOwner);
        if (plugin->sessionsRegistered) {
            Editor::EditorAssetTypes().UnregisterEntitySessions(key);
        }
        PluginStates().erase(key);
    });
    plugins.emplace(context, plugin);
    return plugin;
}

std::vector<prism::MenuItem> MenusOf(const AeUiMenuItem* menus, const std::uint32_t count, const Alive& alive) {
    if (menus == nullptr || count == 0U) {
        return {};
    }
    return ToMenu(menus, count, alive);
}

AeWindow CreateWindow(const AeHost* host, const AeWindowDesc* desc) {
    Plugins::PluginHostContext* context = nullptr;
    const auto plugin = PluginOf(host, context);
    if (!plugin || !OnUiThread() || desc == nullptr || desc->structSize < sizeof(AeWindowDesc) || desc->title == nullptr) {
        return 0U;
    }
    const prism::Ref<prism::Widget> body = WidgetOfHandle(desc->body);
    if (!body) {
        return 0U;
    }
    auto window = std::make_shared<WindowRec>();
    window->id = g_nextId++;
    window->alive = plugin->alive;
    window->title = desc->title;
    window->tabName = Safe(desc->tabName);
    window->icon = IconNamed(Safe(desc->icon));
    window->width = desc->width > 0 ? desc->width : kDefaultWidth;
    window->height = desc->height > 0 ? desc->height : kDefaultHeight;
    window->body = body;
    window->toolbar = desc->toolbar != 0U ? WidgetOfHandle(desc->toolbar) : nullptr;
    if (desc->toolbar != 0U && !window->toolbar) {
        return 0U;
    }
    window->menus = MenusOf(desc->menus, desc->menuCount, plugin->alive);
    window->onFrame = desc->onFrame;
    window->onCloseRequested = desc->onCloseRequested;
    window->user = desc->user;
    Windows().push_back(window);
    return window->id;
}

AeResult CloseWindow(const AeHost* host, const AeWindow id) {
    Plugins::PluginHostContext* context = nullptr;
    const auto plugin = PluginOf(host, context);
    if (!plugin || !OnUiThread()) {
        return AE_ERR_DENIED;
    }
    const auto window = FindWindow(context, plugin->alive, id);
    if (!window) {
        return AE_ERR_NOT_FOUND;
    }
    window->closeNow = true;
    return AE_OK;
}

AeResult FocusWindow(const AeHost* host, const AeWindow id) {
    Plugins::PluginHostContext* context = nullptr;
    const auto plugin = PluginOf(host, context);
    if (!plugin || !OnUiThread()) {
        return AE_ERR_DENIED;
    }
    const auto window = FindWindow(context, plugin->alive, id);
    if (!window) {
        return AE_ERR_NOT_FOUND;
    }
    // The editor owns the OS windows: it raises this one at its next Sync.
    window->focusRequested = true;
    return AE_OK;
}

AeResult SetWindowTitle(const AeHost* host, const AeWindow id, const char* title, const char* tabName) {
    Plugins::PluginHostContext* context = nullptr;
    const auto plugin = PluginOf(host, context);
    if (!plugin || !OnUiThread()) {
        return AE_ERR_DENIED;
    }
    const auto window = FindWindow(context, plugin->alive, id);
    if (!window) {
        return AE_ERR_NOT_FOUND;
    }
    if (title != nullptr) {
        window->title = title;
    }
    if (tabName != nullptr) {
        window->tabName = tabName;
    }
    if (window->tab) {
        window->tab->setName(window->tabName.empty() ? window->title : window->tabName);
    }
    return AE_OK;
}

AeResult SetWindowDirty(const AeHost* host, const AeWindow id, const std::int32_t dirty) {
    Plugins::PluginHostContext* context = nullptr;
    const auto plugin = PluginOf(host, context);
    if (!plugin || !OnUiThread()) {
        return AE_ERR_DENIED;
    }
    const auto window = FindWindow(context, plugin->alive, id);
    if (!window) {
        return AE_ERR_NOT_FOUND;
    }
    window->dirty = dirty != 0;
    if (window->tab) {
        window->tab->setDirty(window->dirty);
    }
    return AE_OK;
}

AeResult SetWindowMenus(const AeHost* host, const AeWindow id, const AeUiMenuItem* menus, const std::uint32_t count) {
    Plugins::PluginHostContext* context = nullptr;
    const auto plugin = PluginOf(host, context);
    if (!plugin || !OnUiThread()) {
        return AE_ERR_DENIED;
    }
    const auto window = FindWindow(context, plugin->alive, id);
    if (!window) {
        return AE_ERR_NOT_FOUND;
    }
    // The header's menus are the ones the window opened with; later calls change what they hold.
    window->menus = MenusOf(menus, count, plugin->alive);
    return AE_OK;
}

AeResult RegisterEntitySessions(const AeHost* host, const AeEntitySessionDesc* desc) {
    Plugins::PluginHostContext* context = nullptr;
    const auto plugin = PluginOf(host, context);
    if (!plugin || !OnUiThread()) {
        return AE_ERR_DENIED;
    }
    if (desc == nullptr || desc->structSize < sizeof(AeEntitySessionDesc) || desc->onOpened == nullptr) {
        return AE_ERR_INVALID_ARGUMENT;
    }
    if (plugin->sessionsRegistered) {
        return AE_ERR_BUSY;
    }
    plugin->sessions = *desc;
    const bool added = Editor::EditorAssetTypes().RegisterEntitySessions(
        context, [id = context->PluginId()](Editor::Editor&, Editor::EditorHost& host, const std::filesystem::path& entity) {
            return MakePluginEntitySession(id, entity, &host);
        });
    if (!added) {
        return AE_ERR_BUSY;
    }
    plugin->sessionsRegistered = true;
    return AE_OK;
}

std::shared_ptr<PluginEntitySession> SessionOf(const std::shared_ptr<PluginWin>& plugin, const AeEntitySession id) {
    const auto it = Sessions().find(id);
    const auto session = it == Sessions().end() ? nullptr : it->second.lock();
    // A plugin reaches only the sessions its own factory made.
    return session && session->Owner() == plugin->alive ? session : nullptr;
}

AeResult SetEntitySlot(const AeHost* host, const AeEntitySession id, const AeWidget widget) {
    Plugins::PluginHostContext* context = nullptr;
    const auto plugin = PluginOf(host, context);
    if (!plugin || !OnUiThread()) {
        return AE_ERR_DENIED;
    }
    const auto session = SessionOf(plugin, id);
    if (!session) {
        return AE_ERR_NOT_FOUND;
    }
    prism::Ref<prism::Widget> slot;
    if (widget != 0U) {
        slot = WidgetOfHandle(widget);
        if (!slot) {
            return AE_ERR_NOT_FOUND;
        }
    }
    session->SetSlot(std::move(slot));
    return AE_OK;
}

AeWorkspace AddWorkspace(const AeHost* host, const AeEntitySession id, const AeWorkspaceDesc* desc) {
    Plugins::PluginHostContext* context = nullptr;
    const auto plugin = PluginOf(host, context);
    if (!plugin || !OnUiThread() || desc == nullptr || desc->structSize < sizeof(AeWorkspaceDesc) || desc->id == nullptr ||
        desc->name == nullptr) {
        return 0U;
    }
    const auto session = SessionOf(plugin, id);
    if (!session || !WidgetOfHandle(desc->body)) {
        return 0U;
    }
    const AeWorkspace handle = g_nextId++;
    const auto workspace = session->Add(*desc, handle);
    std::erase_if(Workspaces(), [](const auto& entry) { return entry.second.expired(); });
    Workspaces().emplace(workspace->Handle(), workspace);
    return workspace->Handle();
}

AeResult CloseWorkspace(const AeHost* host, const AeWorkspace id) {
    Plugins::PluginHostContext* context = nullptr;
    const auto plugin = PluginOf(host, context);
    if (!plugin || !OnUiThread()) {
        return AE_ERR_DENIED;
    }
    const auto it = Workspaces().find(id);
    const auto workspace = it == Workspaces().end() ? nullptr : it->second.lock();
    if (!workspace) {
        return AE_ERR_NOT_FOUND;
    }
    workspace->Close();
    return AE_OK;
}

AeResult SetWorkspaceDirty(const AeHost* host, const AeWorkspace id, const std::int32_t dirty) {
    Plugins::PluginHostContext* context = nullptr;
    const auto plugin = PluginOf(host, context);
    if (!plugin || !OnUiThread()) {
        return AE_ERR_DENIED;
    }
    const auto it = Workspaces().find(id);
    const auto workspace = it == Workspaces().end() ? nullptr : it->second.lock();
    if (!workspace) {
        return AE_ERR_NOT_FOUND;
    }
    workspace->SetDirty(dirty != 0);
    return AE_OK;
}

AeResult AddMenuItem(const AeHost* host, const char* path, const char* shortcut, const char* icon, void (*invoke)(void*),
                     void* user) {
    Plugins::PluginHostContext* context = nullptr;
    const auto plugin = PluginOf(host, context);
    if (!plugin || !OnUiThread()) {
        return AE_ERR_DENIED;
    }
    if (path == nullptr || *path == '\0' || invoke == nullptr) {
        return AE_ERR_INVALID_ARGUMENT;
    }
    prism::MenuExtensions::global().add(
        path, [alive = plugin->alive, invoke, user] {
            if (alive->load()) {
                invoke(user);
            }
        },
        Safe(shortcut), IconNamed(Safe(icon)), 0, plugin->menuOwner);
    return AE_OK;
}

const AeWindowsService kTable{
    {static_cast<std::uint32_t>(sizeof(AeWindowsService)), 1U},
    &CreateWindow,
    &CloseWindow,
    &FocusWindow,
    &SetWindowTitle,
    &SetWindowDirty,
    &SetWindowMenus,
    &RegisterEntitySessions,
    &SetEntitySlot,
    &AddWorkspace,
    &CloseWorkspace,
    &SetWorkspaceDirty,
    &AddMenuItem,
};

} // namespace

const AeWindowsService* WindowsServiceTable() noexcept {
    return &kTable;
}

std::shared_ptr<Editor::IEntityEditorSession> MakePluginEntitySession(const std::string_view pluginId,
                                                                      const std::filesystem::path& entity,
                                                                      Editor::EditorHost* host) {
    for (const auto& [context, plugin] : PluginStates()) {
        if (plugin->id != pluginId || !plugin->sessionsRegistered || !plugin->alive->load()) {
            continue;
        }
        const AeEntitySessionDesc desc = plugin->sessions;
        const AeEntitySession id = g_nextId++;
        auto session = std::make_shared<PluginEntitySession>(id, plugin->alive, host, desc);
        Sessions().emplace(id, session);
        const std::u8string path = entity.generic_u8string();
        desc.onOpened(desc.user, id, std::string(path.begin(), path.end()).c_str());
        return session;
    }
    return nullptr;
}

void RegisterPluginWindowHost() {
    if (!g_windowHost) {
        g_windowHost = std::make_shared<PluginWindowHost>();
        if (!Editor::EditorAssetTypes().RegisterWindowHost(g_windowHost)) {
            g_windowHost.reset();
        }
    }
}

void UnregisterPluginWindowHost() {
    if (g_windowHost) {
        Editor::EditorAssetTypes().UnregisterWindowHost(g_windowHost.get());
        g_windowHost.reset();
    }
}

} // namespace AE::PluginServices
