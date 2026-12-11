// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include "ae_plugin.hpp"
#include "posedrive_document.h"

#include <functional>
#include <memory>
#include <string>

namespace AE::PoseDrive {
class SchemaEditor final : public std::enable_shared_from_this<SchemaEditor> {
public:
    explicit SchemaEditor(std::string path);
    [[nodiscard]] bool Start();
    [[nodiscard]] const std::string& Error() const noexcept { return m_error; }
    [[nodiscard]] bool Dirty() const noexcept { return m_document.IsDirty(); }
    [[nodiscard]] ae::Widget Body(bool toolbar);
    [[nodiscard]] ae::Widget Toolbar();
    [[nodiscard]] std::vector<ae::MenuItem> Menus();
    void Frame();
    void Save();
    void RequestClose(std::function<void()> closed);
    void OnDirtyChanged(std::function<void(bool)> callback) { m_onDirty = std::move(callback); }
private:
    [[nodiscard]] ae::Widget BuildToolbar();
    [[nodiscard]] ae::Widget BuildChannels();
    [[nodiscard]] ae::Widget BuildGroups();
    void EditSettings();
    void EditChannel(int row);
    void RemoveChannel(int row);
    void EditGroup(int row);
    void RemoveGroup(int row);
    void Refresh();
    void RefreshActions();
    int SelectedRow(bool group) const;
    void Changed();
    void SetStatus(const std::string& text, bool error = false);
    std::string m_path, m_error;
    PoseSchemaDocument m_document;
    std::function<void(bool)> m_onDirty;
    bool m_shownDirty = false, m_closeAsked = false;
    ae::Widget m_save, m_undo, m_redo, m_status, m_summary, m_pages;
    ae::Widget m_channelEdit, m_channelRemove, m_groupEdit, m_groupRemove, m_groupEmpty, m_channelEmpty;
    ae::Table m_channels, m_groups;
    std::uint64_t m_revision = 1U, m_shownRevision = 0U;
};
[[nodiscard]] bool OpenSchemaInWindow(const std::string& path);
void ShutdownSchemaEditor();
} // namespace AE::PoseDrive
