// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "editor_asset_type_extension.h"

#include <algorithm>

namespace AE::Editor {

bool EditorAssetTypeRegistry::Register(EditorAssetTypeExtension extension) {
    const bool wellFormed = extension.extension.size() > 1U && extension.extension.front() == '.' &&
                            std::none_of(extension.extension.begin(), extension.extension.end(),
                                         [](const char c) { return c >= 'A' && c <= 'Z'; });
    if (!wellFormed || extension.label.empty() || !extension.create || !extension.open) {
        return false;
    }
    std::lock_guard lock(m_mutex);
    if (std::any_of(m_entries.begin(), m_entries.end(),
                    [&](const EditorAssetTypeExtension& e) { return e.extension == extension.extension && e.assetKind == extension.assetKind; })) {
        return false;
    }
    m_entries.push_back(std::move(extension));
    return true;
}

bool EditorAssetTypeRegistry::Unregister(const std::string& extension, const std::uint32_t assetKind) {
    std::lock_guard lock(m_mutex);
    return std::erase_if(m_entries, [&](const EditorAssetTypeExtension& e) { return e.extension == extension && e.assetKind == assetKind; }) > 0U;
}

EditorAssetTypeExtension EditorAssetTypeRegistry::Find(const std::string& extension, const std::uint32_t assetKind) const {
    std::lock_guard lock(m_mutex);
    for (const EditorAssetTypeExtension& entry : m_entries) {
        if (entry.extension == extension && entry.assetKind == assetKind) {
            return entry;
        }
    }
    return {};
}

std::vector<EditorAssetTypeExtension> EditorAssetTypeRegistry::List() const {
    std::lock_guard lock(m_mutex);
    return m_entries;
}

std::vector<EditorAssetTypeExtension> EditorAssetTypeRegistry::ListCreatable() const {
    auto entries = List();
    std::erase_if(entries, [](const auto& entry) { return entry.hideFromAdd; });
    return entries;
}

bool EditorAssetTypeRegistry::RegisterWindowHost(std::shared_ptr<IEditorAssetWindowHost> host) {
    if (host == nullptr) {
        return false;
    }
    std::lock_guard lock(m_mutex);
    if (std::find(m_hosts.begin(), m_hosts.end(), host) != m_hosts.end()) {
        return false;
    }
    m_hosts.push_back(std::move(host));
    return true;
}

bool EditorAssetTypeRegistry::UnregisterWindowHost(const IEditorAssetWindowHost* host) {
    std::lock_guard lock(m_mutex);
    return std::erase_if(m_hosts, [&](const std::shared_ptr<IEditorAssetWindowHost>& h) { return h.get() == host; }) > 0U;
}

std::vector<std::shared_ptr<IEditorAssetWindowHost>> EditorAssetTypeRegistry::WindowHosts() const {
    std::lock_guard lock(m_mutex);
    return m_hosts;
}

bool EditorAssetTypeRegistry::RegisterEntitySessions(const void* key, EntityEditorSessionFactory factory) {
    if (key == nullptr || !factory) {
        return false;
    }
    std::lock_guard lock(m_mutex);
    if (std::any_of(m_sessionFactories.begin(), m_sessionFactories.end(),
                    [&](const auto& entry) { return entry.first == key; })) {
        return false;
    }
    m_sessionFactories.emplace_back(key, std::move(factory));
    return true;
}

bool EditorAssetTypeRegistry::UnregisterEntitySessions(const void* key) {
    std::lock_guard lock(m_mutex);
    return std::erase_if(m_sessionFactories, [&](const auto& entry) { return entry.first == key; }) > 0U;
}

std::vector<std::shared_ptr<IEntityEditorSession>> EditorAssetTypeRegistry::MakeEntitySessions(
    Editor& editor, EditorHost& host, const std::filesystem::path& entityAsset) const {
    std::vector<std::pair<const void*, EntityEditorSessionFactory>> factories;
    {
        std::lock_guard lock(m_mutex);
        factories = m_sessionFactories;
    }
    std::vector<std::shared_ptr<IEntityEditorSession>> sessions;
    for (const auto& entry : factories) {
        if (std::shared_ptr<IEntityEditorSession> session = entry.second(editor, host, entityAsset)) {
            sessions.push_back(std::move(session));
        }
    }
    return sessions;
}

std::size_t EditorAssetTypeRegistry::Count() const {
    std::lock_guard lock(m_mutex);
    return m_entries.size();
}

EditorAssetTypeRegistry& EditorAssetTypes() {
    static EditorAssetTypeRegistry registry;
    return registry;
}

} // namespace AE::Editor
