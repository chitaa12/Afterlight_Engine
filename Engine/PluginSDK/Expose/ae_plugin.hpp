// Copyright (c) 2026 Westward Studio. All Rights Reserved.

// ae_plugin.hpp - the C++ face of the plugin SDK. Header only: it wraps the plain C service tables (ae_*.h) in small
// classes so a plugin reads like C++ and still crosses the boundary with nothing but C. It includes the SDK's C
// headers and the standard library, and nothing of the engine.
//
//   AE_DEFINE_PLUGIN("vendor.name", "Display Name", 1, 0, 0, capabilities, Initialize, Shutdown)
//
// Everything here runs on the thread that called `initialize` (the editor's UI thread).

#pragma once

#include "ae_animation.h"
#include "ae_assets.h"
#include "ae_graph.h"
#include "ae_character.h"
#include "ae_commands.h"
#include "ae_physics.h"
#include "ae_update.h"
#include "ae_plugin_abi.h"
#include "ae_project.h"
#include "ae_ragdoll.h"
#include "ae_ui.h"
#include "ae_viewport.h"
#include "ae_windows.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace ae {

// ------------------------------------------------------------------------------------------------ the plugin

/// The services a plugin found, and what it keeps alive for the callbacks it gave the editor.
class Plugin final {
public:
    [[nodiscard]] static const AeHost* Host() noexcept {
        return State().host;
    }
    [[nodiscard]] static const AeUiService* Ui() noexcept {
        return State().ui;
    }
    [[nodiscard]] static const AeWindowsService* Windows() noexcept {
        return State().windows;
    }
    [[nodiscard]] static const AeAssetsService* Assets() noexcept {
        return State().assets;
    }
    [[nodiscard]] static const AeProjectService* Project() noexcept {
        return State().project;
    }
    [[nodiscard]] static const AePhysicsService* Physics() noexcept {
        return State().physics;
    }
    [[nodiscard]] static const AeCharacterService* Character() noexcept {
        return State().character;
    }
    [[nodiscard]] static const AeRagdollService* Ragdoll() noexcept {
        return State().ragdoll;
    }
    [[nodiscard]] static const AeUpdateService* Update() noexcept {
        return State().update;
    }
    [[nodiscard]] static const AeCommandsService* Commands() noexcept {
        return State().commands;
    }
    [[nodiscard]] static const AeViewportService* Viewport() noexcept {
        return State().viewport;
    }
    [[nodiscard]] static const AeGraphService* Graph() noexcept {
        return State().graph;
    }
    [[nodiscard]] static const AeAnimationService* Animation() noexcept {
        return State().animation;
    }

    static void Log(const int32_t level, const char* category, const std::string& message) {
        if (State().host != nullptr && State().host->log != nullptr) {
            State().host->log(State().host, level, category, message.c_str());
        }
    }

    /// Called by AE_DEFINE_PLUGIN before the plugin's own initialize: finds the services the plugin declared.
    static void Bind(const AeHost* host) {
        Context& state = State();
        state.host = host;
        state.ui = Find<AeUiService>(host, AE_SERVICE_UI);
        state.windows = Find<AeWindowsService>(host, AE_SERVICE_WINDOWS);
        state.assets = Find<AeAssetsService>(host, AE_SERVICE_ASSETS);
        state.project = Find<AeProjectService>(host, AE_SERVICE_PROJECT);
        state.physics = Find<AePhysicsService>(host, AE_SERVICE_PHYSICS);
        state.character = Find<AeCharacterService>(host, AE_SERVICE_CHARACTER);
        state.update = Find<AeUpdateService>(host, AE_SERVICE_UPDATE);
        state.ragdoll = Find<AeRagdollService>(host, AE_SERVICE_RAGDOLL);
        state.commands = Find<AeCommandsService>(host, AE_SERVICE_COMMANDS);
        state.viewport = Find<AeViewportService>(host, AE_SERVICE_VIEWPORT);
        state.graph = Find<AeGraphService>(host, AE_SERVICE_GRAPH);
        state.animation = Find<AeAnimationService>(host, AE_SERVICE_ANIMATION);
    }

    /// Called by AE_DEFINE_PLUGIN after the plugin's own shutdown: frees what the callbacks pointed at.
    static void Release() {
        Context& state = State();
        for (void* const slot : state.slots) {
            // Only slots that were never freed by their widget are left.
            state.freeSlot[slot](slot);
        }
        state.slots.clear();
        state.freeSlot.clear();
        state.menuSlots.clear();
        state.previousMenuSlots.clear();
        state = Context{};
    }

    /// Keeps `value` alive until its widget goes (or the plugin unloads): the `user` pointer of a C callback.
    template <class T>
    static T* Keep(T* value) {
        Context& state = State();
        state.slots.insert(value);
        state.freeSlot[value] = [](void* raw) { delete static_cast<T*>(raw); };
        return value;
    }
    template <class T>
    static void Drop(T* value) {
        Context& state = State();
        if (state.slots.erase(value) != 0U) {
            state.freeSlot.erase(value);
            delete value;
        }
    }

    /// Menu actions live until their popup is surely gone: the two newest menus.
    static void BeginMenu() {
        Context& state = State();
        state.previousMenuSlots = std::move(state.menuSlots);
        state.menuSlots.clear();
    }
    static void KeepForMenu(std::shared_ptr<void> value) {
        State().menuSlots.push_back(std::move(value));
    }

private:
    struct Context final {
        const AeHost* host = nullptr;
        const AeUiService* ui = nullptr;
        const AeWindowsService* windows = nullptr;
        const AeAssetsService* assets = nullptr;
        const AeProjectService* project = nullptr;
        const AePhysicsService* physics = nullptr;
        const AeCharacterService* character = nullptr;
        const AeUpdateService* update = nullptr;
        const AeRagdollService* ragdoll = nullptr;
        const AeCommandsService* commands = nullptr;
        const AeViewportService* viewport = nullptr;
        const AeGraphService* graph = nullptr;
        const AeAnimationService* animation = nullptr;
        std::set<void*> slots;
        std::map<void*, void (*)(void*)> freeSlot;
        std::deque<std::shared_ptr<void>> menuSlots;
        std::deque<std::shared_ptr<void>> previousMenuSlots;
    };
    static Context& State() {
        static Context state;
        return state;
    }
    template <class T>
    static const T* Find(const AeHost* host, const char* id) {
        return static_cast<const T*>(host->getService(host, id));
    }
};

// ------------------------------------------------------------------------------------------------ widgets

/// One event a widget sent.
struct Event final {
    AeEventKind kind = 0;
    int row = -1;
    int column = -1;
    float value = 0.0F;
    float x = 0.0F;
    float y = 0.0F;
    std::string text;
};

/// How a child sits in its parent.
struct Slot final {
    float stretch = 0.0F;
    float margin[4]{0.0F, 0.0F, 0.0F, 0.0F}; // left, top, right, bottom
    int halign = AE_ALIGN_FILL;
    int valign = AE_ALIGN_FILL;
    float paneSize = 0.0F;
    float paneMinSize = 0.0F;

    static Slot Fill(const float stretch = 1.0F) {
        Slot slot;
        slot.stretch = stretch;
        return slot;
    }
    static Slot Pad(const float all) {
        Slot slot;
        slot.margin[0] = slot.margin[1] = slot.margin[2] = slot.margin[3] = all;
        return slot;
    }
    static Slot Aligned(const int h, const int v) {
        Slot slot;
        slot.halign = h;
        slot.valign = v;
        return slot;
    }
    static Slot Pane(const float size, const float minSize = 0.0F) {
        Slot slot;
        slot.paneSize = size;
        slot.paneMinSize = minSize;
        return slot;
    }
    Slot& Stretch(const float value) {
        stretch = value;
        return *this;
    }
    Slot& Margin(const float l, const float t, const float r, const float b) {
        margin[0] = l;
        margin[1] = t;
        margin[2] = r;
        margin[3] = b;
        return *this;
    }
};

/// A widget of the editor, by handle. Copies share the handle; it is released with the last copy. A widget that went
/// into a parent lives on in it.
class Widget {
public:
    Widget() = default;
    explicit Widget(const AeWidgetKind kind) {
        if (kind != 0 && Plugin::Ui() != nullptr) {
            Adopt(Plugin::Ui()->create(Plugin::Host(), kind));
        }
    }
    /// Takes over a handle another service made (a viewport).
    static Widget From(const AeWidget handle) {
        Widget widget;
        widget.Adopt(handle);
        return widget;
    }

    [[nodiscard]] explicit operator bool() const noexcept {
        return m_handle != nullptr && m_handle->id != 0U;
    }
    [[nodiscard]] AeWidget Id() const noexcept {
        return m_handle != nullptr ? m_handle->id : 0U;
    }

    // text
    Widget& Text(const std::string& text) {
        return SetText(AE_TEXT_VALUE, text);
    }
    Widget& Tooltip(const std::string& text) {
        return SetText(AE_TEXT_TOOLTIP, text);
    }
    Widget& Placeholder(const std::string& text) {
        return SetText(AE_TEXT_PLACEHOLDER, text);
    }
    Widget& Icon(const std::string& name) {
        return SetText(AE_TEXT_ICON, name);
    }
    Widget& Font(const std::string& name) {
        return SetText(AE_TEXT_FONT, name);
    }
    Widget& Color(const std::string& name) {
        return SetText(AE_TEXT_COLOR, name);
    }
    Widget& Items(const std::vector<std::string>& items) {
        std::string joined;
        for (std::size_t i = 0U; i < items.size(); ++i) {
            joined += (i == 0U ? "" : "\n") + items[i];
        }
        return SetText(AE_TEXT_ITEMS, joined);
    }
    Widget& SetText(const AeTextProp prop, const std::string& text) {
        if (*this) {
            Plugin::Ui()->setText(Plugin::Host(), Id(), prop, text.c_str());
        }
        return *this;
    }
    [[nodiscard]] std::string GetText(const AeTextProp prop = AE_TEXT_VALUE) const {
        if (!*this) {
            return {};
        }
        std::string text(256U, '\0');
        std::uint32_t needed = Plugin::Ui()->getText(Plugin::Host(), Id(), prop, text.data(), static_cast<std::uint32_t>(text.size()));
        if (needed > text.size()) {
            text.assign(needed, '\0');
            Plugin::Ui()->getText(Plugin::Host(), Id(), prop, text.data(), static_cast<std::uint32_t>(text.size()));
        }
        text.resize(std::strlen(text.c_str()));
        return text;
    }

    // numbers
    Widget& Set(const AeNumberProp prop, const double value) {
        if (*this) {
            Plugin::Ui()->setNumber(Plugin::Host(), Id(), prop, value);
        }
        return *this;
    }
    [[nodiscard]] double Get(const AeNumberProp prop) const {
        double value = 0.0;
        if (*this) {
            Plugin::Ui()->getNumber(Plugin::Host(), Id(), prop, &value);
        }
        return value;
    }
    Widget& Value(const double v) {
        return Set(AE_NUM_VALUE, v);
    }
    Widget& Range(const double lo, const double hi) {
        return Set(AE_NUM_MIN, lo).Set(AE_NUM_MAX, hi);
    }
    Widget& Checked(const bool on) {
        return Set(AE_NUM_CHECKED, on ? 1.0 : 0.0);
    }
    Widget& Enabled(const bool on) {
        return Set(AE_NUM_ENABLED, on ? 1.0 : 0.0);
    }
    Widget& Visible(const bool on) {
        return Set(AE_NUM_VISIBLE, on ? 1.0 : 0.0);
    }
    Widget& Selected(const int index) {
        return Set(AE_NUM_SELECTED, index);
    }
    Widget& Spacing(const double v) {
        return Set(AE_NUM_SPACING, v);
    }
    Widget& Padding(const double v) {
        return Set(AE_NUM_PADDING, v);
    }
    Widget& FixedWidth(const double v) {
        return Set(AE_NUM_FIXED_WIDTH, v);
    }
    Widget& FixedHeight(const double v) {
        return Set(AE_NUM_FIXED_HEIGHT, v);
    }
    Widget& MinWidth(const double v) {
        return Set(AE_NUM_MIN_WIDTH, v);
    }
    Widget& MinHeight(const double v) {
        return Set(AE_NUM_MIN_HEIGHT, v);
    }
    Widget& Style(const int style) {
        return Set(AE_NUM_STYLE, style);
    }
    [[nodiscard]] bool IsChecked() const {
        return Get(AE_NUM_CHECKED) != 0.0;
    }
    [[nodiscard]] int SelectedIndex() const {
        return static_cast<int>(Get(AE_NUM_SELECTED));
    }

    // tree
    Widget& Add(const Widget& child, const Slot& slot = Slot{}) {
        if (*this && child) {
            AeSlot raw{};
            raw.structSize = sizeof(raw);
            raw.stretch = slot.stretch;
            raw.marginLeft = slot.margin[0];
            raw.marginTop = slot.margin[1];
            raw.marginRight = slot.margin[2];
            raw.marginBottom = slot.margin[3];
            raw.halign = slot.halign;
            raw.valign = slot.valign;
            raw.paneSize = slot.paneSize;
            raw.paneMinSize = slot.paneMinSize;
            Plugin::Ui()->add(Plugin::Host(), Id(), child.Id(), &raw);
        }
        return *this;
    }
    Widget& Clear() {
        if (*this) {
            Plugin::Ui()->clear(Plugin::Host(), Id());
        }
        return *this;
    }

    // events
    using Handler = std::function<void(const Event&)>;
    Widget& On(const AeEventKind kind, Handler handler) {
        if (!*this) {
            return *this;
        }
        auto* slot = Plugin::Keep(new Handler(std::move(handler)));
        Plugin::Ui()->setCallback(Plugin::Host(), Id(), kind, &Trampoline, slot);
        Plugin::Ui()->addDestroyHandler(Plugin::Host(), Id(), &Free, slot);
        return *this;
    }
    Widget& OnClick(std::function<void()> fn) {
        return On(AE_EVENT_CLICK, [fn = std::move(fn)](const Event&) { fn(); });
    }
    Widget& OnChanged(Handler fn) {
        return On(AE_EVENT_CHANGED, std::move(fn));
    }
    Widget& OnCommit(Handler fn) {
        return On(AE_EVENT_COMMIT, std::move(fn));
    }
    Widget& OnSelect(std::function<void()> fn) {
        return On(AE_EVENT_SELECT, [fn = std::move(fn)](const Event&) { fn(); });
    }
    Widget& OnActivate(Handler fn) {
        return On(AE_EVENT_ACTIVATE, std::move(fn));
    }
    Widget& OnContext(Handler fn) {
        return On(AE_EVENT_CONTEXT, std::move(fn));
    }
    /// Table: a left click on a cell (`row`, `column`, and the click's `x`, `y` to place a menu at).
    Widget& OnCellClick(Handler fn) {
        return On(AE_EVENT_CELL, std::move(fn));
    }

private:
    struct Handle final {
        AeWidget id = 0U;
        ~Handle() {
            if (id != 0U && Plugin::Ui() != nullptr) {
                Plugin::Ui()->release(Plugin::Host(), id);
            }
        }
    };
    void Adopt(const AeWidget id) {
        if (id != 0U) {
            m_handle = std::make_shared<Handle>();
            m_handle->id = id;
        }
    }
    static void Trampoline(void* user, const AeUiEvent* raw) {
        Event event;
        event.kind = raw->kind;
        event.row = raw->row;
        event.column = raw->column;
        event.value = raw->value;
        event.x = raw->x;
        event.y = raw->y;
        event.text = raw->text != nullptr ? raw->text : "";
        (*static_cast<Handler*>(user))(event);
    }
    static void Free(void* user) {
        Plugin::Drop(static_cast<Handler*>(user));
    }

    std::shared_ptr<Handle> m_handle;
};

inline Widget VBox(const double spacing = 0.0) {
    Widget widget(AE_WIDGET_VBOX);
    return std::move(widget.Spacing(spacing));
}
inline Widget HBox(const double spacing = 0.0) {
    Widget widget(AE_WIDGET_HBOX);
    return std::move(widget.Spacing(spacing));
}
inline Widget Panel() {
    return Widget(AE_WIDGET_PANEL);
}
inline Widget Scroll() {
    return Widget(AE_WIDGET_SCROLL);
}
inline Widget Stack() {
    return Widget(AE_WIDGET_STACK);
}
inline Widget SplitH() {
    return Widget(AE_WIDGET_SPLITTER_H);
}
inline Widget SplitV() {
    return Widget(AE_WIDGET_SPLITTER_V);
}
inline Widget Separator() {
    return Widget(AE_WIDGET_SEPARATOR);
}
inline Widget Label(const std::string& text) {
    Widget widget(AE_WIDGET_LABEL);
    return std::move(widget.Text(text));
}
inline Widget Button(const std::string& text, const std::string& icon = {}) {
    Widget widget(AE_WIDGET_BUTTON);
    widget.Text(text);
    if (!icon.empty()) {
        widget.Icon(icon);
    }
    return widget;
}
inline Widget ToolButton(const std::string& icon, const std::string& tooltip, const std::string& text = {}) {
    Widget widget(AE_WIDGET_TOOL_BUTTON);
    widget.Icon(icon).Tooltip(tooltip);
    if (!text.empty()) {
        widget.Text(text);
    }
    return widget;
}
inline Widget TextInput(const std::string& text = {}, const std::string& placeholder = {}) {
    Widget widget(AE_WIDGET_TEXT_INPUT);
    widget.Text(text).Placeholder(placeholder);
    return widget;
}
inline Widget CheckBox(const std::string& text, const bool checked = false) {
    Widget widget(AE_WIDGET_CHECKBOX);
    widget.Text(text).Checked(checked);
    return widget;
}
inline Widget Combo(const std::vector<std::string>& items, const int selected = 0) {
    Widget widget(AE_WIDGET_COMBO);
    widget.Items(items).Selected(selected);
    return widget;
}
inline Widget Segmented(const std::vector<std::string>& items, const int selected = 0) {
    Widget widget(AE_WIDGET_SEGMENTED);
    widget.Items(items).Selected(selected);
    return widget;
}
inline Widget Slider(const double lo, const double hi, const double value) {
    Widget widget(AE_WIDGET_SLIDER);
    widget.Range(lo, hi).Value(value);
    return widget;
}
class Timeline final : public Widget {
public:
    Timeline() : Widget(Supported() ? AE_WIDGET_TIMELINE : 0) {}
    [[nodiscard]] static bool Supported() noexcept {
        const auto* ui = Plugin::Ui();
        return ui && ui->header.version >= 2U &&
               ui->header.structSize >= offsetof(AeUiService, timelineSetHierarchy) && ui->timelineSetTracks != nullptr;
    }
    void Tracks(const double start, const double end, const std::vector<const char*>& names,
                const std::vector<AeUiTimelineSpan>& spans) const {
        if (*this && Supported()) {
            Plugin::Ui()->timelineSetTracks(Plugin::Host(), Id(), start, end, names.data(),
                                          static_cast<std::uint32_t>(names.size()), spans.data(),
                                          static_cast<std::uint32_t>(spans.size()));
        }
    }
    [[nodiscard]] static bool SupportsHierarchy() noexcept {
        const auto* ui = Plugin::Ui();
        return ui && ui->header.version >= 3U && ui->header.structSize >= sizeof(AeUiService) && ui->timelineSetHierarchy;
    }
    void Hierarchy(const double start, const double end, const std::vector<AeUiTimelineTrack>& tracks,
                   const std::vector<AeUiTimelineSpan>& spans) const {
        if (*this && SupportsHierarchy()) {
            Plugin::Ui()->timelineSetHierarchy(Plugin::Host(), Id(), start, end, tracks.data(),
                                              static_cast<std::uint32_t>(tracks.size()), spans.data(),
                                              static_cast<std::uint32_t>(spans.size()));
        }
    }
};

inline Widget Progress() {
    return Widget(AE_WIDGET_PROGRESS);
}

/// A table whose cells the plugin answers for.
class Table final : public Widget {
public:
    struct Column {
        std::string id;
        std::string title;
        float width = 120.0F;
        float minWidth = 40.0F;
        int halign = AE_ALIGN_START;
    };
    using CellText = std::function<std::string(int row, int column)>;

    Table() : Widget(AE_WIDGET_TABLE) {}

    Table& Columns(const std::vector<Column>& columns) {
        std::vector<AeUiColumn> raw;
        raw.reserve(columns.size());
        for (const Column& column : columns) {
            raw.push_back(AeUiColumn{sizeof(AeUiColumn), column.id.c_str(), column.title.c_str(), column.width, column.minWidth,
                                     column.halign});
        }
        if (*this && !raw.empty()) {
            Plugin::Ui()->tableSetColumns(Plugin::Host(), Id(), raw.data(), static_cast<std::uint32_t>(raw.size()));
        }
        return *this;
    }
    Table& Cells(CellText cells) {
        if (*this) {
            auto* slot = Plugin::Keep(new CellText(std::move(cells)));
            Plugin::Ui()->tableSetCellText(Plugin::Host(), Id(), &Copy, slot);
            Plugin::Ui()->addDestroyHandler(Plugin::Host(), Id(), &Free, slot);
        }
        return *this;
    }
    Table& Rows(const int count) {
        Set(AE_NUM_ROWS, count);
        return *this;
    }
    /// Whether a click on a header sorts the rows (on by default). Set it after `Columns`.
    Table& Sortable(const bool on) {
        Set(AE_NUM_SORTABLE, on ? 1.0 : 0.0);
        return *this;
    }
    [[nodiscard]] std::vector<int> Selection() const {
        std::vector<int> rows(64U);
        if (!*this) {
            return {};
        }
        const std::uint32_t count =
            Plugin::Ui()->tableSelection(Plugin::Host(), Id(), rows.data(), static_cast<std::uint32_t>(rows.size()));
        if (count > rows.size()) {
            rows.resize(count);
            Plugin::Ui()->tableSelection(Plugin::Host(), Id(), rows.data(), count);
        }
        rows.resize(count);
        return rows;
    }
    Table& Refresh() {
        if (*this) {
            Plugin::Ui()->tableRefresh(Plugin::Host(), Id());
        }
        return *this;
    }

private:
    static std::uint32_t Copy(void* user, const int32_t row, const int32_t column, char* buffer, const std::uint32_t capacity) {
        const std::string text = (*static_cast<CellText*>(user))(row, column);
        const std::uint32_t needed = static_cast<std::uint32_t>(text.size() + 1U);
        if (buffer != nullptr && capacity > 0U) {
            const std::uint32_t count = std::min<std::uint32_t>(capacity - 1U, static_cast<std::uint32_t>(text.size()));
            std::memcpy(buffer, text.data(), count);
            buffer[count] = '\0';
        }
        return needed;
    }
    static void Free(void* user) {
        Plugin::Drop(static_cast<CellText*>(user));
    }
};

// ------------------------------------------------------------------------------------------------ menus

struct MenuItem final {
    std::string label;
    std::string shortcut;
    std::string icon;
    bool enabled = true;
    bool separator = false;
    std::function<void()> invoke;
    std::vector<MenuItem> children;

    static MenuItem Sep() {
        MenuItem item;
        item.separator = true;
        return item;
    }
    static MenuItem Item(std::string label, std::function<void()> invoke, std::string shortcut = {}, std::string icon = {}) {
        MenuItem item;
        item.label = std::move(label);
        item.invoke = std::move(invoke);
        item.shortcut = std::move(shortcut);
        item.icon = std::move(icon);
        return item;
    }
    static MenuItem Submenu(std::string label, std::vector<MenuItem> children) {
        MenuItem item;
        item.label = std::move(label);
        item.children = std::move(children);
        return item;
    }
    MenuItem& Disabled() {
        enabled = false;
        return *this;
    }
};

/// The C form of a menu: the items and the strings and callbacks they point at, alive together.
class MenuData final {
public:
    explicit MenuData(const std::vector<MenuItem>& items) {
        m_state = std::make_shared<State>();
        m_state->items = Build(*m_state, items);
        Plugin::KeepForMenu(m_state);
    }
    [[nodiscard]] const AeUiMenuItem* Items() const noexcept {
        return m_state->items.data();
    }
    [[nodiscard]] std::uint32_t Count() const noexcept {
        return static_cast<std::uint32_t>(m_state->items.size());
    }

private:
    struct State final {
        std::vector<AeUiMenuItem> items;
        std::deque<std::string> strings;
        std::deque<std::function<void()>> actions;
        std::deque<std::vector<AeUiMenuItem>> children;
    };
    static std::vector<AeUiMenuItem> Build(State& state, const std::vector<MenuItem>& items) {
        std::vector<AeUiMenuItem> out;
        for (const MenuItem& item : items) {
            AeUiMenuItem raw{};
            raw.structSize = sizeof(raw);
            raw.separator = item.separator ? 1 : 0;
            raw.enabled = item.enabled ? 1 : 0;
            if (!item.separator) {
                state.strings.push_back(item.label);
                raw.label = state.strings.back().c_str();
                if (!item.shortcut.empty()) {
                    state.strings.push_back(item.shortcut);
                    raw.shortcut = state.strings.back().c_str();
                }
                if (!item.icon.empty()) {
                    state.strings.push_back(item.icon);
                    raw.icon = state.strings.back().c_str();
                }
                if (!item.children.empty()) {
                    state.children.push_back(Build(state, item.children));
                    raw.children = state.children.back().data();
                    raw.childCount = static_cast<std::uint32_t>(state.children.back().size());
                } else if (item.invoke) {
                    state.actions.push_back(item.invoke);
                    raw.invoke = [](void* user) { (*static_cast<std::function<void()>*>(user))(); };
                    raw.user = &state.actions.back();
                }
            }
            out.push_back(raw);
        }
        return out;
    }
    std::shared_ptr<State> m_state;
};

/// Popups over the window the plugin's widgets are in.
inline void ShowMenu(const std::vector<MenuItem>& items, const float x, const float y) {
    if (Plugin::Ui() != nullptr && !items.empty()) {
        Plugin::BeginMenu();
        const MenuData data(items);
        Plugin::Ui()->showMenu(Plugin::Host(), data.Items(), data.Count(), x, y);
    }
}
inline void ShowSearchMenu(const std::vector<MenuItem>& items, const Widget& anchor, const std::string& placeholder = "Search") {
    if (Plugin::Ui() != nullptr && !items.empty()) {
        Plugin::BeginMenu();
        const MenuData data(items);
        Plugin::Ui()->showSearchMenu(Plugin::Host(), data.Items(), data.Count(), anchor.Id(), placeholder.c_str());
    }
}

struct DialogButton final {
    std::string label;
    bool primary = false;
    std::function<void()> action;
};
inline void ShowDialog(const std::string& title, const Widget& content, std::vector<DialogButton> buttons, const float width = 440.0F) {
    if (Plugin::Ui() == nullptr || buttons.empty()) {
        return;
    }
    struct Held final {
        std::vector<DialogButton> buttons;
        std::vector<AeUiDialogButton> raw;
    };
    // The dialog's buttons answer until the editor closes it; they go with the plugin.
    auto* held = Plugin::Keep(new Held{std::move(buttons), {}});
    for (const DialogButton& button : held->buttons) {
        AeUiDialogButton raw{};
        raw.structSize = sizeof(raw);
        raw.label = button.label.c_str();
        raw.primary = button.primary ? 1 : 0;
        raw.invoke = [](void* user) {
            const auto* action = static_cast<const std::function<void()>*>(user);
            if (*action) {
                (*action)();
            }
        };
        raw.user = const_cast<std::function<void()>*>(&button.action);
        held->raw.push_back(raw);
    }
    Plugin::Ui()->showDialog(Plugin::Host(), title.c_str(), content.Id(), held->raw.data(),
                             static_cast<std::uint32_t>(held->raw.size()), width);
}

// ------------------------------------------------------------------------------------------------ windows

struct WindowSpec final {
    std::string title;
    std::string tabName;
    std::string icon;
    int width = 1100;
    int height = 720;
    Widget body;
    Widget toolbar;
    std::vector<MenuItem> menus; // each a submenu: label and children
    std::function<void()> onFrame;
    std::function<void()> onCloseRequested;
};

class Window final {
public:
    Window() = default;
    /// Opens a window (it appears on the next frame). Empty when the editor cannot open one.
    static Window Open(WindowSpec spec) {
        Window window;
        if (Plugin::Windows() == nullptr || !spec.body) {
            return window;
        }
        auto* state = Plugin::Keep(new State);
        state->onFrame = std::move(spec.onFrame);
        state->onCloseRequested = std::move(spec.onCloseRequested);
        Plugin::BeginMenu();
        const MenuData menus(spec.menus);
        AeWindowDesc desc{};
        desc.structSize = sizeof(desc);
        desc.title = spec.title.c_str();
        desc.tabName = spec.tabName.empty() ? nullptr : spec.tabName.c_str();
        desc.icon = spec.icon.empty() ? nullptr : spec.icon.c_str();
        desc.width = spec.width;
        desc.height = spec.height;
        desc.body = spec.body.Id();
        desc.toolbar = spec.toolbar.Id();
        desc.menus = spec.menus.empty() ? nullptr : menus.Items();
        desc.menuCount = spec.menus.empty() ? 0U : menus.Count();
        desc.onFrame = &Frame;
        desc.onCloseRequested = &CloseRequested;
        desc.user = state;
        window.m_id = Plugin::Windows()->createWindow(Plugin::Host(), &desc);
        if (window.m_id == 0U) {
            Plugin::Drop(state);
        }
        return window;
    }
    [[nodiscard]] explicit operator bool() const noexcept {
        return m_id != 0U;
    }
    void Close() {
        if (m_id != 0U) {
            Plugin::Windows()->closeWindow(Plugin::Host(), m_id);
        }
    }
    void Focus() {
        if (m_id != 0U) {
            Plugin::Windows()->focusWindow(Plugin::Host(), m_id);
        }
    }
    void SetTitle(const std::string& title, const std::string& tabName = {}) {
        if (m_id != 0U) {
            Plugin::Windows()->setWindowTitle(Plugin::Host(), m_id, title.c_str(), tabName.empty() ? nullptr : tabName.c_str());
        }
    }
    void SetDirty(const bool dirty) {
        if (m_id != 0U) {
            Plugin::Windows()->setWindowDirty(Plugin::Host(), m_id, dirty ? 1 : 0);
        }
    }
    void SetMenus(const std::vector<MenuItem>& menus) {
        if (m_id != 0U) {
            Plugin::BeginMenu();
            const MenuData data(menus);
            Plugin::Windows()->setWindowMenus(Plugin::Host(), m_id, data.Items(), data.Count());
        }
    }

private:
    struct State final {
        std::function<void()> onFrame;
        std::function<void()> onCloseRequested;
    };
    static void Frame(void* user) {
        const auto* state = static_cast<State*>(user);
        if (state->onFrame) {
            state->onFrame();
        }
    }
    static void CloseRequested(void* user) {
        const auto* state = static_cast<State*>(user);
        if (state->onCloseRequested) {
            state->onCloseRequested();
        }
    }
    AeWindow m_id = 0U;
};

struct WorkspaceSpec final {
    std::string id;
    std::string name;
    std::string icon;
    Widget body;
    std::function<void(bool shown)> onFrame;
    std::function<void()> onSave;
    std::function<void()> onCloseRequested;
};

class Workspace final {
public:
    Workspace() = default;
    explicit Workspace(const AeWorkspace id) : m_id(id) {}
    [[nodiscard]] explicit operator bool() const noexcept {
        return m_id != 0U;
    }
    void SetDirty(const bool dirty) {
        if (m_id != 0U) {
            Plugin::Windows()->setWorkspaceDirty(Plugin::Host(), m_id, dirty ? 1 : 0);
        }
    }
    void Close() {
        if (m_id != 0U) {
            Plugin::Windows()->closeWorkspace(Plugin::Host(), m_id);
        }
    }

private:
    AeWorkspace m_id = 0U;
};

/// One open Entity Editor.
class EntitySession final {
public:
    EntitySession(const AeEntitySession id, std::string path) : m_id(id), m_path(std::move(path)) {}
    [[nodiscard]] AeEntitySession Id() const noexcept {
        return m_id;
    }
    [[nodiscard]] const std::string& Path() const noexcept {
        return m_path;
    }
    /// A widget in the tab row after the entity's own tab.
    void SetSlot(const Widget& widget) {
        Plugin::Windows()->setEntitySlot(Plugin::Host(), m_id, widget.Id());
    }
    /// Adds a tab and shows it; an id that is open already shows that tab.
    Workspace AddWorkspace(WorkspaceSpec spec) {
        auto* state = Plugin::Keep(new WorkspaceState{std::move(spec.onFrame), std::move(spec.onSave), std::move(spec.onCloseRequested)});
        AeWorkspaceDesc desc{};
        desc.structSize = sizeof(desc);
        desc.id = spec.id.c_str();
        desc.name = spec.name.c_str();
        desc.icon = spec.icon.empty() ? nullptr : spec.icon.c_str();
        desc.body = spec.body.Id();
        desc.onFrame = [](void* user, const int32_t shown) {
            const auto* s = static_cast<WorkspaceState*>(user);
            if (s->onFrame) {
                s->onFrame(shown != 0);
            }
        };
        desc.onSave = [](void* user) {
            const auto* s = static_cast<WorkspaceState*>(user);
            if (s->onSave) {
                s->onSave();
            }
        };
        desc.onCloseRequested = [](void* user) {
            const auto* s = static_cast<WorkspaceState*>(user);
            if (s->onCloseRequested) {
                s->onCloseRequested();
            }
        };
        desc.user = state;
        const AeWorkspace id = Plugin::Windows()->addWorkspace(Plugin::Host(), m_id, &desc);
        if (id == 0U) {
            Plugin::Drop(state);
        }
        return Workspace(id);
    }

private:
    struct WorkspaceState final {
        std::function<void(bool)> onFrame;
        std::function<void()> onSave;
        std::function<void()> onCloseRequested;
    };
    AeEntitySession m_id;
    std::string m_path;
};

/// Hears of every Entity Editor that opens and closes. One registration per plugin.
inline bool RegisterEntitySessions(std::function<void(EntitySession&)> opened, std::function<void(AeEntitySession)> closed = {}) {
    if (Plugin::Windows() == nullptr || !opened) {
        return false;
    }
    struct Hooks final {
        std::function<void(EntitySession&)> opened;
        std::function<void(AeEntitySession)> closed;
    };
    auto* hooks = Plugin::Keep(new Hooks{std::move(opened), std::move(closed)});
    AeEntitySessionDesc desc{};
    desc.structSize = sizeof(desc);
    desc.onOpened = [](void* user, const AeEntitySession session, const char* path) {
        EntitySession wrapped(session, path != nullptr ? path : "");
        static_cast<Hooks*>(user)->opened(wrapped);
    };
    desc.onClosed = [](void* user, const AeEntitySession session) {
        const auto* h = static_cast<Hooks*>(user);
        if (h->closed) {
            h->closed(session);
        }
    };
    desc.user = hooks;
    return Plugin::Windows()->registerEntitySessions(Plugin::Host(), &desc) == AE_OK;
}

/// An entry in the editor's menu bar by path ("Tools/Pose Drive/Open Documentation").
inline bool AddMenuItem(const std::string& path, std::function<void()> invoke, const std::string& shortcut = {},
                        const std::string& icon = {}) {
    if (Plugin::Windows() == nullptr || !invoke) {
        return false;
    }
    auto* action = Plugin::Keep(new std::function<void()>(std::move(invoke)));
    return Plugin::Windows()->addMenuItem(
               Plugin::Host(), path.c_str(), shortcut.empty() ? nullptr : shortcut.c_str(), icon.empty() ? nullptr : icon.c_str(),
               [](void* user) { (*static_cast<std::function<void()>*>(user))(); }, action) == AE_OK;
}

// ------------------------------------------------------------------------------------------------ assets

struct AssetType final {
    std::string extension; // with its dot, lower case
    std::string label;
    std::string group;
    std::uint32_t assetKind = 0U;
    std::function<bool(const std::string& path)> create;
    std::function<bool(const std::string& path)> open;
    bool hideFromAdd = false;
};

inline bool RegisterAssetType(AssetType type) {
    if (Plugin::Assets() == nullptr || !type.create || !type.open) {
        return false;
    }
    struct Hooks final {
        AssetType type;
    };
    auto* hooks = Plugin::Keep(new Hooks{std::move(type)});
    AeAssetTypeDesc desc{};
    desc.structSize = sizeof(desc);
    desc.extension = hooks->type.extension.c_str();
    desc.label = hooks->type.label.c_str();
    desc.addGroup = hooks->type.group.c_str();
    desc.assetKind = hooks->type.assetKind;
    desc.flags = hooks->type.hideFromAdd ? AE_ASSET_TYPE_HIDE_FROM_ADD : 0U;
    desc.create = [](void* user, const char* path) -> AeResult {
        return static_cast<Hooks*>(user)->type.create(path) ? AE_OK : AE_ERR_FAILED;
    };
    desc.open = [](void* user, const char* path) -> AeResult {
        return static_cast<Hooks*>(user)->type.open(path) ? AE_OK : AE_ERR_FAILED;
    };
    desc.user = hooks;
    return Plugin::Assets()->registerAssetType(Plugin::Host(), &desc) == AE_OK;
}

[[nodiscard]] inline std::string ContentRoot() {
    if (Plugin::Project() == nullptr) {
        return {};
    }
    std::string text(512U, '\0');
    const std::uint32_t needed = Plugin::Project()->copyContentRoot(Plugin::Host(), text.data(), static_cast<std::uint32_t>(text.size()));
    if (needed == 0U) {
        return {};
    }
    if (needed > text.size()) {
        text.assign(needed, '\0');
        Plugin::Project()->copyContentRoot(Plugin::Host(), text.data(), static_cast<std::uint32_t>(text.size()));
    }
    text.resize(std::strlen(text.c_str()));
    return text;
}

struct ProjectFile final {
    std::string path; // relative to the content root
    std::uint64_t guid = 0U;
};

[[nodiscard]] inline std::vector<ProjectFile> ListFiles(const std::string& extension) {
    std::vector<ProjectFile> files;
    if (Plugin::Project() != nullptr) {
        Plugin::Project()->listFiles(
            Plugin::Host(), extension.c_str(),
            [](void* user, const char* path, const std::uint64_t guid) {
                static_cast<std::vector<ProjectFile>*>(user)->push_back(ProjectFile{path, guid});
            },
            &files);
    }
    return files;
}

[[nodiscard]] inline std::vector<ProjectFile> ListAssets(const std::uint32_t kind) {
    std::vector<ProjectFile> files;
    const AeProjectService* const project = Plugin::Project();
    if (project != nullptr && project->header.version >= 2U &&
        project->header.structSize >= sizeof(AeProjectService) && project->listAssets != nullptr) {
        project->listAssets(
            Plugin::Host(), kind,
            [](void* user, const char* path, const std::uint64_t guid) {
                static_cast<std::vector<ProjectFile>*>(user)->push_back(ProjectFile{path, guid});
            },
            &files);
    }
    return files;
}

[[nodiscard]] inline std::string ResolveGuid(const std::uint64_t guid) {
    if (Plugin::Project() == nullptr) {
        return {};
    }
    std::string text(512U, '\0');
    const std::uint32_t needed = Plugin::Project()->resolveGuid(Plugin::Host(), guid, text.data(), static_cast<std::uint32_t>(text.size()));
    if (needed == 0U) {
        return {};
    }
    if (needed > text.size()) {
        text.assign(needed, '\0');
        Plugin::Project()->resolveGuid(Plugin::Host(), guid, text.data(), static_cast<std::uint32_t>(text.size()));
    }
    text.resize(std::strlen(text.c_str()));
    return text;
}

/// The payload of a `.ae*` asset file of `kind` (AE_ASSET_KIND_*), or nothing when it is missing or of another kind.
[[nodiscard]] inline std::optional<std::string> ReadAssetFile(const std::string& absolutePath, const std::uint32_t kind) {
    if (Plugin::Project() == nullptr || Plugin::Project()->readAssetFile == nullptr) {
        return std::nullopt;
    }
    const std::uint32_t size = Plugin::Project()->readAssetFile(Plugin::Host(), absolutePath.c_str(), kind, nullptr, 0U);
    if (size == 0U) {
        return std::nullopt;
    }
    std::string payload(size, '\0');
    const std::uint32_t got =
        Plugin::Project()->readAssetFile(Plugin::Host(), absolutePath.c_str(), kind, reinterpret_cast<std::uint8_t*>(payload.data()), size);
    if (got != size) {
        return std::nullopt;
    }
    return payload;
}

/// Indexes an already-written native asset and assigns it a project GUID. Not available on v1 service hosts.
[[nodiscard]] inline bool RegisterWrittenProjectAsset(const std::string& absolutePath, const std::uint32_t kind) {
    const AeAssetsService* const assets = Plugin::Assets();
    return assets != nullptr && assets->header.version >= 2U && assets->header.structSize >= sizeof(AeAssetsService) &&
           assets->registerProjectAsset != nullptr &&
           assets->registerProjectAsset(Plugin::Host(), absolutePath.c_str(), kind) == AE_OK;
}

/// Writes `payload` as an asset file of `kind`. Only the extensions the plugin registered as its own asset types.
inline bool WriteAssetFile(const std::string& absolutePath, const std::uint32_t kind, const std::string& payload) {
    return Plugin::Assets() != nullptr && Plugin::Assets()->writeAssetFile != nullptr &&
           Plugin::Assets()->writeAssetFile(Plugin::Host(), absolutePath.c_str(), kind,
                                            reinterpret_cast<const std::uint8_t*>(payload.data()),
                                            static_cast<std::uint32_t>(payload.size())) == AE_OK;
}

// ------------------------------------------------------------------------------------------------ viewport

/// A 3D view in a panel: the widget to place, and what it draws.
class View final {
public:
    View() {
        if (Plugin::Viewport() != nullptr) {
            m_widget = Widget::From(Plugin::Viewport()->createView(Plugin::Host()));
        }
    }
    [[nodiscard]] const Widget& GetWidget() const noexcept {
        return m_widget;
    }
    [[nodiscard]] explicit operator bool() const noexcept {
        return static_cast<bool>(m_widget);
    }
    void SetBones(const std::vector<AeViewBone>& bones) {
        if (m_widget) {
            Plugin::Viewport()->setBones(Plugin::Host(), m_widget.Id(), bones.data(), static_cast<std::uint32_t>(bones.size()));
        }
    }
    [[nodiscard]] bool SupportsLines() const noexcept {
        const auto* service = Plugin::Viewport();
        return m_widget && service != nullptr && service->header.version >= 2U &&
               service->header.structSize >= offsetof(AeViewportService, startReplay) && service->setLines != nullptr;
    }
    void SetLines(const std::vector<AeViewLine>& lines) {
        if (SupportsLines()) {
            Plugin::Viewport()->setLines(Plugin::Host(), m_widget.Id(), lines.data(), static_cast<std::uint32_t>(lines.size()));
        }
    }
    [[nodiscard]] bool SupportsReplay() const noexcept {
        const auto* service = Plugin::Viewport();
        return m_widget && service != nullptr && service->header.version >= 3U &&
               service->header.structSize >= offsetof(AeViewportService, setReplayTrajectories) &&
               service->startReplay && service->stopReplay && service->showReplay;
    }
    [[nodiscard]] bool SupportsReplayTrajectories() const noexcept {
        const auto* service = Plugin::Viewport();
        return SupportsReplay() && service->header.version >= 4U &&
               service->header.structSize >= sizeof(AeViewportService) && service->setReplayTrajectories;
    }
    void SetReplayTrajectories(const std::vector<AeViewLine>& prediction, bool showRecordedTravel) {
        if (SupportsReplayTrajectories()) {
            Plugin::Viewport()->setReplayTrajectories(Plugin::Host(), m_widget.Id(), prediction.data(),
                static_cast<std::uint32_t>(prediction.size()), showRecordedTravel ? 1 : 0);
        }
    }
    [[nodiscard]] bool StartReplay(std::uint32_t index, std::uint32_t generation,
                                   AeViewportReplayRecorded callback, void* user) {
        return SupportsReplay() &&
               Plugin::Viewport()->startReplay(Plugin::Host(), m_widget.Id(), index, generation, callback, user) == AE_OK;
    }
    void StopReplay() {
        if (SupportsReplay()) Plugin::Viewport()->stopReplay(Plugin::Host(), m_widget.Id());
    }
    [[nodiscard]] AeViewportReplayInfo ShowReplay(std::uint64_t ordinal) {
        AeViewportReplayInfo info{};
        if (SupportsReplay()) Plugin::Viewport()->showReplay(Plugin::Host(), m_widget.Id(), ordinal, &info);
        return info;
    }
    void Frame(const float x, const float y, const float z, const float radius) {
        if (m_widget) {
            const float focus[3] = {x, y, z};
            Plugin::Viewport()->frame(Plugin::Host(), m_widget.Id(), focus, radius);
        }
    }

private:
    Widget m_widget;
};

// ------------------------------------------------------------------------------------------------ animation clips

[[nodiscard]] inline bool AnimationServiceHasEvents(const AeAnimationService* service) noexcept {
    return service != nullptr && service->header.version >= 2U &&
           service->header.structSize >= offsetof(AeAnimationService, inspectClipFile) &&
           service->eventCount != nullptr && service->clipEvent != nullptr;
}

[[nodiscard]] inline bool AnimationServiceHasClipInspector(const AeAnimationService* service) noexcept {
    return service != nullptr && service->header.version >= 3U &&
           service->header.structSize >= sizeof(AeAnimationService) && service->inspectClipFile != nullptr;
}

[[nodiscard]] inline AeResult InspectClipFile(const std::string& path, AeClipFileSummary& summary) {
    const AeAnimationService* service = Plugin::Animation();
    return AnimationServiceHasClipInspector(service)
               ? service->inspectClipFile(Plugin::Host(), path.c_str(), &summary)
               : AE_ERR_UNSUPPORTED;
}

/// A clip file, read only. Released with the last copy.
class Clip final {
public:
    struct Bone final {
        std::string name;
        int parent = -1;
        float position[3]{};
        float rotation[4]{0.0F, 0.0F, 0.0F, 1.0F};
        float scale[3]{1.0F, 1.0F, 1.0F};
    };

    /// A named instant in the clip (an animation event).
    struct Event final {
        std::string id;
        double timeSeconds = 0.0;
    };

    Clip() = default;
    [[nodiscard]] static Clip Load(const std::string& path) {
        Clip clip;
        if (Plugin::Animation() == nullptr) {
            return clip;
        }
        const AeClip handle = Plugin::Animation()->loadClip(Plugin::Host(), path.c_str());
        if (handle == 0U) {
            return clip;
        }
        clip.m_handle = std::shared_ptr<Handle>(new Handle{handle});
        AeClipInfo info{};
        info.structSize = sizeof(info);
        Plugin::Animation()->clipInfo(Plugin::Host(), handle, &info);
        clip.m_duration = info.durationSeconds;
        clip.m_skeletal = info.skeletal != 0;
        clip.m_conformed = info.conformed != 0;
        char id[256] = {};
        Plugin::Animation()->clipId(Plugin::Host(), handle, id, sizeof(id));
        clip.m_id = id;
        for (std::uint32_t i = 0U; i < info.boneCount; ++i) {
            AeRestBone raw{};
            raw.structSize = sizeof(raw);
            Plugin::Animation()->restBone(Plugin::Host(), handle, i, &raw);
            Bone bone;
            bone.name = raw.name != nullptr ? raw.name : "";
            bone.parent = raw.parent;
            std::copy(raw.position, raw.position + 3, bone.position);
            std::copy(raw.rotation, raw.rotation + 4, bone.rotation);
            std::copy(raw.scale, raw.scale + 3, bone.scale);
            clip.m_bones.push_back(std::move(bone));
        }
        // Events came with version 2 of the service; an older host has none to give.
        const AeAnimationService* service = Plugin::Animation();
        if (AnimationServiceHasEvents(service)) {
            const std::uint32_t count = service->eventCount(Plugin::Host(), handle);
            for (std::uint32_t i = 0U; i < count; ++i) {
                AeClipEvent raw{};
                raw.structSize = sizeof(raw);
                if (service->clipEvent(Plugin::Host(), handle, i, &raw) == AE_OK) {
                    clip.m_events.push_back(Event{raw.id != nullptr ? raw.id : "", raw.timeSeconds});
                }
            }
        }
        return clip;
    }
    [[nodiscard]] explicit operator bool() const noexcept {
        return m_handle != nullptr;
    }
    [[nodiscard]] const std::string& Id() const noexcept {
        return m_id;
    }
    [[nodiscard]] double Duration() const noexcept {
        return m_duration;
    }
    [[nodiscard]] bool Skeletal() const noexcept {
        return m_skeletal;
    }
    [[nodiscard]] bool Conformed() const noexcept {
        return m_conformed;
    }
    [[nodiscard]] const std::vector<Bone>& Bones() const noexcept {
        return m_bones;
    }
    /// The clip's events in time order; empty when the host is older than version 2 of the animation service.
    [[nodiscard]] const std::vector<Event>& Events() const noexcept {
        return m_events;
    }
    /// The local transform of every bone at `time` (clamped, or wrapped when `looping`).
    [[nodiscard]] bool Sample(const double time, const bool looping, std::vector<AeBoneTransform>& out) const {
        out.resize(m_bones.size());
        return m_handle != nullptr &&
               Plugin::Animation()->sampleLocal(Plugin::Host(), m_handle->id, time, looping ? 1 : 0, out.data(),
                                                static_cast<std::uint32_t>(out.size())) == AE_OK;
    }

private:
    struct Handle final {
        AeClip id = 0U;
        ~Handle() {
            if (id != 0U && Plugin::Animation() != nullptr) {
                Plugin::Animation()->releaseClip(Plugin::Host(), id);
            }
        }
    };
    std::shared_ptr<Handle> m_handle;
    std::string m_id;
    double m_duration = 0.0;
    bool m_skeletal = false;
    bool m_conformed = false;
    std::vector<Bone> m_bones;
    std::vector<Event> m_events;
};

// ------------------------------------------------------------------------------------------------ graph nodes

/// A node's settings and the graph's parameters, as a step or a validation sees them.
class GraphNode final {
public:
    explicit GraphNode(const AeGraphNodeView* view) : m_view(view) {}
    [[nodiscard]] std::string Name() const {
        return Copy([this](char* b, std::uint32_t c) { return Plugin::Graph()->nodeName(m_view, b, c); });
    }
    [[nodiscard]] std::uint32_t SettingCount() const {
        return Plugin::Graph()->settingCount(m_view);
    }
    [[nodiscard]] std::string SettingName(const std::uint32_t index, int32_t* kind = nullptr) const {
        return Copy([&](char* b, std::uint32_t c) { return Plugin::Graph()->settingName(m_view, index, b, c, kind); });
    }
    [[nodiscard]] bool Number(const char* name, double& value) const {
        return Plugin::Graph()->settingNumber(m_view, name, &value) == AE_OK;
    }
    [[nodiscard]] double NumberOr(const char* name, const double fallback) const {
        double value = fallback;
        return Number(name, value) ? value : fallback;
    }
    [[nodiscard]] bool Text(const char* name, std::string& value) const {
        if (Plugin::Graph()->settingText(m_view, name, nullptr, 0U) == 0U) {
            return false;
        }
        value = Copy([&](char* b, std::uint32_t c) { return Plugin::Graph()->settingText(m_view, name, b, c); });
        return true;
    }

private:
    template <class Fn>
    static std::string Copy(Fn fn) {
        std::string text(256U, '\0');
        const std::uint32_t needed = fn(text.data(), static_cast<std::uint32_t>(text.size()));
        if (needed == 0U) {
            return {};
        }
        if (needed > text.size()) {
            text.assign(needed, '\0');
            fn(text.data(), static_cast<std::uint32_t>(text.size()));
        }
        text.resize(std::strlen(text.c_str()));
        return text;
    }
    const AeGraphNodeView* m_view;
};

/// What a physics query found (see ae_physics.h).
struct PhysicsHit final {
    std::uint64_t entity = 0U;
    float point[3]{};
    float normal[3]{};
    float distance = 0.0F;
    bool conservative = false;
    bool startedInside = false;
};

namespace detail {
[[nodiscard]] inline std::optional<PhysicsHit> ToHit(const std::uint32_t found, const AePhysicsHit& hit) {
    if (found == 0U) {
        return std::nullopt;
    }
    PhysicsHit out;
    out.entity = hit.entity;
    std::copy(hit.point, hit.point + 3, out.point);
    std::copy(hit.normal, hit.normal + 3, out.normal);
    out.distance = hit.distance;
    out.conservative = (hit.flags & AE_PHYSICS_HIT_CONSERVATIVE) != 0U;
    out.startedInside = (hit.flags & AE_PHYSICS_HIT_STARTED_INSIDE) != 0U;
    return out;
}
} // namespace detail

/// A ray against the world's colliders; nothing when it hits none, the input is unusable or the host has no physics.
[[nodiscard]] inline std::optional<PhysicsHit> Raycast(const float (&origin)[3], const float (&direction)[3], const float maxDistance,
                                                       const std::uint32_t layerMask = 0xFFFFFFFFU) {
    if (Plugin::Physics() == nullptr) {
        return std::nullopt;
    }
    AePhysicsHit hit{};
    return detail::ToHit(Plugin::Physics()->raycast(Plugin::Host(), origin, direction, maxDistance, layerMask, &hit), hit);
}

[[nodiscard]] inline std::optional<PhysicsHit> SphereCast(const float (&origin)[3], const float (&direction)[3], const float radius,
                                                          const float maxDistance, const std::uint32_t layerMask = 0xFFFFFFFFU) {
    if (Plugin::Physics() == nullptr) {
        return std::nullopt;
    }
    AePhysicsHit hit{};
    return detail::ToHit(Plugin::Physics()->sphereCast(Plugin::Host(), origin, direction, radius, maxDistance, layerMask, &hit), hit);
}

[[nodiscard]] inline std::optional<PhysicsHit> CapsuleCast(const float (&origin)[3], const float (&direction)[3], const float radius,
                                                           const float height, const float maxDistance,
                                                           const std::uint32_t layerMask = 0xFFFFFFFFU) {
    if (Plugin::Physics() == nullptr) {
        return std::nullopt;
    }
    AePhysicsHit hit{};
    return detail::ToHit(
        Plugin::Physics()->capsuleCast(Plugin::Host(), origin, direction, radius, height, maxDistance, layerMask, &hit), hit);
}

namespace detail {
struct UpdateSlot final {
    std::function<void(float)> run;
};
/// The handlers a plugin registered. They stay until the library unloads, so a handler that unregisters itself while it
/// runs never frees the code it is running.
inline std::vector<std::unique_ptr<UpdateSlot>>& UpdateSlots() {
    static std::vector<std::unique_ptr<UpdateSlot>> slots;
    return slots;
}
} // namespace detail

/// Calls `handler(deltaSeconds)` once per frame while the game simulates (see ae_update.h). The handle (not 0) to give
/// `UnregisterUpdate`, or 0 when the host has no update service, refused (the plugin lacks the capability, or has 32
/// handlers already) or `handler` is empty.
[[nodiscard]] inline std::uint64_t RegisterUpdate(std::function<void(float)> handler) {
    if (Plugin::Update() == nullptr || !handler) {
        return 0U;
    }
    auto slot = std::make_unique<detail::UpdateSlot>();
    slot->run = std::move(handler);
    std::uint64_t handle = 0U;
    const AeResult result = Plugin::Update()->registerUpdate(
        Plugin::Host(), [](void* user, const float delta) { static_cast<detail::UpdateSlot*>(user)->run(delta); }, slot.get(), &handle);
    if (result != AE_OK) {
        return 0U;
    }
    detail::UpdateSlots().push_back(std::move(slot));
    return handle;
}

inline bool UnregisterUpdate(const std::uint64_t handle) {
    return Plugin::Update() != nullptr && Plugin::Update()->unregisterUpdate(Plugin::Host(), handle) == AE_OK;
}

namespace detail {
struct CommandSlot final {
    std::function<std::string(const std::string&)> run;
    /// An answer that did not fit the buffer: the host asks again at once with a bigger one, and gets this, so a handler
    /// with effects (starting a takedown) runs once.
    bool hasPending = false;
    std::string pendingArguments;
    std::string pendingAnswer;
};
inline std::vector<std::unique_ptr<CommandSlot>>& CommandSlots() {
    static std::vector<std::unique_ptr<CommandSlot>> slots;
    return slots;
}
inline std::uint32_t RunCommand(void* user, const char* argumentsJson, char* buffer, const std::uint32_t capacity) {
    auto* slot = static_cast<CommandSlot*>(user);
    const std::string arguments = argumentsJson != nullptr ? argumentsJson : "";
    std::string answer;
    if (slot->hasPending && slot->pendingArguments == arguments) {
        answer = std::move(slot->pendingAnswer);
    } else {
        try {
            answer = slot->run(arguments);
        } catch (...) {
            answer = R"({"ok":false,"error":"the command failed"})";
        }
    }
    slot->hasPending = false;
    slot->pendingAnswer.clear();
    const std::size_t needed = answer.size() + 1U;
    if (buffer != nullptr && capacity > 0U) {
        const std::size_t copy = std::min<std::size_t>(answer.size(), capacity - 1U);
        std::copy(answer.begin(), answer.begin() + static_cast<std::ptrdiff_t>(copy), buffer);
        buffer[copy] = '\0';
    }
    if (needed > capacity) {
        slot->hasPending = true;
        slot->pendingArguments = arguments;
        slot->pendingAnswer = std::move(answer);
    }
    return static_cast<std::uint32_t>(needed);
}
} // namespace detail

/// Offers `handler` to the game under `name` (see ae_commands.h): it takes the JSON text of the arguments and returns the
/// JSON text of the answer. False when the host has no commands service or refused (the capability, the name, a name
/// already taken, the limit). The handler stays until the library unloads.
inline bool RegisterCommand(const std::string& name, std::function<std::string(const std::string&)> handler) {
    if (Plugin::Commands() == nullptr || !handler) {
        return false;
    }
    auto slot = std::make_unique<detail::CommandSlot>();
    slot->run = std::move(handler);
    if (Plugin::Commands()->registerCommand(Plugin::Host(), name.c_str(), &detail::RunCommand, slot.get()) != AE_OK) {
        return false;
    }
    detail::CommandSlots().push_back(std::move(slot));
    return true;
}

inline bool UnregisterCommand(const std::string& name) {
    return Plugin::Commands() != nullptr && Plugin::Commands()->unregisterCommand(Plugin::Host(), name.c_str()) == AE_OK;
}

/// Whether the character has a ragdoll the host can hand to the physics (see ae_ragdoll.h); false with no such service.
[[nodiscard]] inline bool HasRagdoll(const std::uint64_t entity) {
    return Plugin::Ragdoll() != nullptr && Plugin::Ragdoll()->hasRagdoll(Plugin::Host(), entity) != 0U;
}

/// The body goes limp (or powered), with an extra velocity in metres per second.
inline AeResult ActivateRagdoll(const std::uint64_t entity, const float (&velocity)[3], const bool powered = false) {
    if (Plugin::Ragdoll() == nullptr) {
        return AE_ERR_UNSUPPORTED;
    }
    const AeRagdollRequest request{sizeof(AeRagdollRequest), powered ? 1 : 0, {velocity[0], velocity[1], velocity[2]}};
    return Plugin::Ragdoll()->activate(Plugin::Host(), entity, &request);
}

inline AeResult RecoverRagdoll(const std::uint64_t entity) {
    return Plugin::Ragdoll() == nullptr ? AE_ERR_UNSUPPORTED : Plugin::Ragdoll()->recover(Plugin::Host(), entity);
}

inline AeResult ReleaseRagdoll(const std::uint64_t entity) {
    return Plugin::Ragdoll() == nullptr ? AE_ERR_UNSUPPORTED : Plugin::Ragdoll()->release(Plugin::Host(), entity);
}

/// A character as `ae.character.v1` sees it: where it stands and which way it faces (see ae_character.h).
struct CharacterPose final {
    float position[3]{};
    float yaw = 0.0F;
};

/// What `ae.character.v1` says of the clip a plugin plays on a character.
struct CharacterClipState final {
    bool active = false;
    bool atEnd = false;
    std::uint64_t clip = 0U;
    double timeSeconds = 0.0;
    float weight = 0.0F;
};

/// Whether `entity` (as `ae.physics.v1` names it) is a character the host can act on; false with no such service.
[[nodiscard]] inline bool IsCharacter(const std::uint64_t entity) {
    return Plugin::Character() != nullptr && Plugin::Character()->isCharacter(Plugin::Host(), entity) != 0U;
}

[[nodiscard]] inline std::optional<CharacterPose> GetCharacterPose(const std::uint64_t entity) {
    if (Plugin::Character() == nullptr) {
        return std::nullopt;
    }
    AeCharacterPose pose{sizeof(AeCharacterPose), {}, 0.0F};
    if (Plugin::Character()->pose(Plugin::Host(), entity, &pose) != AE_OK) {
        return std::nullopt;
    }
    CharacterPose out;
    out.position[0] = pose.position[0];
    out.position[1] = pose.position[1];
    out.position[2] = pose.position[2];
    out.yaw = pose.yaw;
    return out;
}

/// The host's own answer: AE_OK, or why the character was not placed (see ae_character.h).
inline AeResult SetCharacterPose(const std::uint64_t entity, const CharacterPose& pose) {
    if (Plugin::Character() == nullptr) {
        return AE_ERR_UNSUPPORTED;
    }
    const AeCharacterPose wire{sizeof(AeCharacterPose), {pose.position[0], pose.position[1], pose.position[2]}, pose.yaw};
    return Plugin::Character()->setPose(Plugin::Host(), entity, &wire);
}

inline AeResult PlayCharacterClip(const std::uint64_t entity, const std::uint64_t clip, const double timeSeconds, const float speed,
                                  const bool loop, const float fadeSeconds) {
    if (Plugin::Character() == nullptr) {
        return AE_ERR_UNSUPPORTED;
    }
    const AeCharacterClipRequest request{sizeof(AeCharacterClipRequest), clip, timeSeconds, speed, loop ? 1 : 0, fadeSeconds};
    return Plugin::Character()->playClip(Plugin::Host(), entity, &request);
}

inline AeResult ReleaseCharacterClip(const std::uint64_t entity, const float fadeSeconds) {
    return Plugin::Character() == nullptr ? AE_ERR_UNSUPPORTED : Plugin::Character()->releaseClip(Plugin::Host(), entity, fadeSeconds);
}

[[nodiscard]] inline std::optional<CharacterClipState> GetCharacterClipState(const std::uint64_t entity) {
    if (Plugin::Character() == nullptr) {
        return std::nullopt;
    }
    AeCharacterClipState state{sizeof(AeCharacterClipState), 0, 0, 0U, 0.0, 0.0F};
    if (Plugin::Character()->clipState(Plugin::Host(), entity, &state) != AE_OK) {
        return std::nullopt;
    }
    return CharacterClipState{state.active != 0, state.atEnd != 0, state.clip, state.timeSeconds, state.weight};
}

struct LiveGraphOwner final {
    std::uint32_t index = 0U;
    std::uint32_t generation = 0U;
    std::uint32_t nodeId = 0U;
    bool operator==(const LiveGraphOwner&) const = default;
};

[[nodiscard]] inline std::optional<LiveGraphOwner> GraphLiveOwner(const AeGraphStep& step) noexcept {
    if (step.structSize < offsetof(AeGraphStep, isLive) + sizeof(step.isLive) || step.isLive == 0) {
        return std::nullopt;
    }
    return LiveGraphOwner{step.ownerIndex, step.ownerGeneration, step.graphNodeId};
}

class GraphContext final {
public:
    explicit GraphContext(const AeGraphStepContext* context) : m_context(context) {}
    [[nodiscard]] bool Number(const char* name, double& value) const {
        return Plugin::Graph()->parameterNumber(m_context, name, &value) == AE_OK;
    }
    [[nodiscard]] bool Vector(const char* name, float (&xyz)[3]) const {
        return Plugin::Graph()->parameterVector(m_context, name, xyz) == AE_OK;
    }

private:
    const AeGraphStepContext* m_context;
};

/// What a node of a type keeps between steps.
class GraphNodeInstance {
public:
    virtual ~GraphNodeInstance() = default;
    [[nodiscard]] virtual std::unique_ptr<GraphNodeInstance> Clone() const = 0;
    /// True when `out` holds a change to play; false to carry on with the current animation.
    [[nodiscard]] virtual bool Step(const GraphContext& context, const AeGraphStep& step, AeGraphPlayback& out) = 0;
    [[nodiscard]] virtual std::string Explain() const {
        return {};
    }
};

/// One setting a node type offers, for the editor's controls (see `GraphNodeType::Fields`).
struct GraphField final {
    enum class Kind { Number, Bool, Text, Choice, Bone };
    Kind kind = Kind::Text;
    /// The name the setting has in the node (what `GraphNode::Number` and `GraphNode::Text` are asked for).
    std::string name;
    /// What the author reads; the name when empty.
    std::string label;
    std::string tooltip;
    /// Number: the range and the step of the field.
    double minimum = -1.0e6;
    double maximum = 1.0e6;
    double step = 0.01;
    /// What a new node starts with (the number for a Number and a Bool, the text for a Text and a Choice).
    double defaultNumber = 0.0;
    std::string defaultText;
    /// Choice: what can be chosen. The empty text always stands for "none".
    std::vector<std::string> choices;
};

class GraphNodeType {
public:
    virtual ~GraphNodeType() = default;
    [[nodiscard]] virtual std::string Name() const = 0;
    [[nodiscard]] virtual bool OfferedInPalette() const noexcept { return true; }
    /// The settings an author can set on `node`, for the editor; they may depend on the node's own settings. Empty
    /// when the type does not describe them.
    [[nodiscard]] virtual std::vector<GraphField> Fields(const GraphNode& node) const {
        static_cast<void>(node);
        return {};
    }
    /// Why the node's settings cannot be used; empty when they can.
    [[nodiscard]] virtual std::string Validate(const GraphNode& node) const = 0;
    [[nodiscard]] virtual std::unique_ptr<GraphNodeInstance> Create(const GraphNode& node) const = 0;
};

inline bool RegisterGraphNodeType(std::shared_ptr<GraphNodeType> type) {
    if (Plugin::Graph() == nullptr || !type) {
        return false;
    }
    struct Held final {
        std::shared_ptr<GraphNodeType> type;
        std::string name;
    };
    std::string name = type->Name();
    auto* held = Plugin::Keep(new Held{std::move(type), std::move(name)});
    static const auto copyOut = [](const std::string& text, char* buffer, const std::uint32_t capacity) -> std::uint32_t {
        if (text.empty()) {
            return 0U;
        }
        const std::uint32_t needed = static_cast<std::uint32_t>(text.size() + 1U);
        if (buffer != nullptr && capacity > 0U) {
            const std::uint32_t count = std::min<std::uint32_t>(capacity - 1U, static_cast<std::uint32_t>(text.size()));
            std::memcpy(buffer, text.data(), count);
            buffer[count] = '\0';
        }
        return needed;
    };
    AeGraphNodeType desc{};
    desc.structSize = sizeof(desc);
    desc.typeName = held->name.c_str();
    desc.user = held;
    desc.flags = held->type->OfferedInPalette() ? 0U : AE_GRAPH_NODE_HIDE_FROM_PALETTE;
    desc.validate = [](void* user, const AeGraphNodeView* node, char* buffer, const std::uint32_t capacity) -> std::uint32_t {
        return copyOut(static_cast<Held*>(user)->type->Validate(GraphNode(node)), buffer, capacity);
    };
    desc.create = [](void* user, const AeGraphNodeView* node) -> void* {
        return static_cast<Held*>(user)->type->Create(GraphNode(node)).release();
    };
    desc.clone = [](void*, void* instance) -> void* {
        return static_cast<GraphNodeInstance*>(instance)->Clone().release();
    };
    desc.destroy = [](void*, void* instance) { delete static_cast<GraphNodeInstance*>(instance); };
    desc.step = [](void*, void* instance, const AeGraphStepContext* context, const AeGraphStep* step, AeGraphPlayback* out) -> int32_t {
        return static_cast<GraphNodeInstance*>(instance)->Step(GraphContext(context), *step, *out) ? 1 : 0;
    };
    desc.explain = [](void*, void* instance, char* buffer, const std::uint32_t capacity) -> std::uint32_t {
        return copyOut(static_cast<GraphNodeInstance*>(instance)->Explain(), buffer, capacity);
    };
    desc.describe = [](void* user, const AeGraphNodeView* node, char* buffer, const std::uint32_t capacity) -> std::uint32_t {
        // A tab or a line break inside a text would shift every field after it: they become spaces.
        const auto clean = [](std::string text) {
            std::ranges::replace_if(text, [](const char c) { return c == '\t' || c == '\n' || c == '\r'; }, ' ');
            return text;
        };
        const auto decimal = [](const double value) {
            char number[48];
            std::snprintf(number, sizeof(number), "%.9g", value);
            return std::string(number);
        };
        std::string lines;
        for (const GraphField& field : static_cast<Held*>(user)->type->Fields(GraphNode(node))) {
            const char* kind = field.kind == GraphField::Kind::Number ? "number" : field.kind == GraphField::Kind::Bool ? "bool"
                               : field.kind == GraphField::Kind::Text ? "text" : field.kind == GraphField::Kind::Bone ? "bone" : "choice";
            lines += std::string(kind) + '\t' + clean(field.name) + '\t' + clean(field.label) + '\t' + clean(field.tooltip) + '\t' +
                     decimal(field.minimum) + '\t' + decimal(field.maximum) + '\t' + decimal(field.step) + '\t' + decimal(field.defaultNumber) +
                     '\t' + clean(field.defaultText);
            for (const std::string& choice : field.choices) {
                lines += '\t' + clean(choice);
            }
            lines += '\n';
        }
        return copyOut(lines, buffer, capacity);
    };
    return Plugin::Graph()->registerNodeType(Plugin::Host(), &desc) == AE_OK;
}

} // namespace ae

// ------------------------------------------------------------------------------------------------ the entry point

/// Defines the plugin's entry point. `capabilities` is a `const char* const[]`; `init` returns 0 for success.
#define AE_DEFINE_PLUGIN(ID, NAME, MAJOR, MINOR, PATCH, CAPABILITIES, INIT, SHUTDOWN)                                         \
    namespace {                                                                                                               \
    int32_t AePluginInitialize(const AeHost* host) {                                                                          \
        ::ae::Plugin::Bind(host);                                                                                             \
        return (INIT)();                                                                                                      \
    }                                                                                                                         \
    void AePluginShutdown(const AeHost*) {                                                                                    \
        (SHUTDOWN)();                                                                                                         \
        ::ae::Plugin::Release();                                                                                              \
    }                                                                                                                         \
    const AePluginDescriptor kAePluginDescriptor{AE_PLUGIN_ABI_VERSION,                                                       \
                                                 static_cast<uint32_t>(sizeof(AePluginDescriptor)),                           \
                                                 ID,                                                                          \
                                                 NAME,                                                                        \
                                                 MAJOR,                                                                       \
                                                 MINOR,                                                                       \
                                                 PATCH,                                                                       \
                                                 0U,                                                                          \
                                                 AE_ENGINE_PROTOCOL_VERSION,                                                  \
                                                 CAPABILITIES,                                                                \
                                                 static_cast<uint32_t>(sizeof(CAPABILITIES) / sizeof(CAPABILITIES[0])),       \
                                                 &AePluginInitialize,                                                         \
                                                 &AePluginShutdown};                                                          \
    }                                                                                                                         \
    extern "C" AE_PLUGIN_EXPORT const AePluginDescriptor* AeNativePluginEntry() {                                             \
        return &kAePluginDescriptor;                                                                                          \
    }
