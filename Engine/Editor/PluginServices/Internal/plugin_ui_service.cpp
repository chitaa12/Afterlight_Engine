// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "plugin_services_internal.h"

#include "plugin_host_context.h"
#include "plugin_services_editor.h"
#include "prism/Canvas.h"
#include "prism/Containers.h"
#include "prism/Controls.h"
#include "prism/Layouts.h"
#include "prism/Menu.h"
#include "prism/SearchMenu.h"
#include "prism/TableView.h"
#include "prism/TextInput.h"
#include "prism/Views.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace AE::PluginServices {

namespace {

/// A scrub-only track panel. Reuse the slider's focus, drag capture and accessibility rather than inventing
/// another input path. The label gutter never participates in scrubbing.
class TrackTimeline final : public prism::Slider {
public:
    struct Span {
        std::uint32_t track;
        double start, end;
        std::string label;
        int accent;
    };
    struct Track {
        std::string id;
        std::string label;
        int parent;
        bool expanded;
        std::vector<std::size_t> children;
        unsigned depth = 0U;
    };
    TrackTimeline() : Slider(0.0F, 1.0F, 0.0F) {}
    prism::Callback<int, const std::string&> onTrackSelected;
    void Tracks(double begin, double end, std::vector<Track> tracks, std::vector<Span> spans) {
        std::unordered_map<std::string, bool> previous;
        for (const auto& track : m_tracks) {
            if (!track.id.empty()) previous.emplace(track.id, track.expanded);
        }
        m_roots.clear();
        for (std::size_t i = 0; i < tracks.size(); ++i) {
            auto& track = tracks[i];
            if (const auto old = previous.find(track.id); old != previous.end()) track.expanded = old->second;
            if (track.parent < 0) {
                m_roots.push_back(i);
            } else {
                auto& parent = tracks[static_cast<std::size_t>(track.parent)];
                parent.children.push_back(i);
                track.depth = parent.depth + 1U;
            }
        }
        if (!m_selected.empty() && std::ranges::none_of(tracks, [&](const Track& track) {
            return track.id == m_selected;
        })) m_selected.clear();
        m_hierarchy = !tracks.empty() && !tracks.front().id.empty();
        m_begin = begin;
        m_end = end;
        m_tracks = std::move(tracks);
        m_spans = std::move(spans);
        RebuildRows();
    }
    prism::Vec2 measure(prism::Vec2) override {
        return m_desired = constrain({240.0F, RowHeight() * static_cast<float>(1U + m_visible.size())});
    }
    void paint(prism::Canvas& c) override {
        const auto& t = prism::theme();
        const float rowHeight = RowHeight();
        const float left = Left(), right = Right();
        const float width = right - left;
        const double length = m_end - m_begin;
        const auto x = [&](const double time) {
            return left + static_cast<float>(length > 0.0 ? (time - m_begin) / length : 0.0) * width;
        };
        const prism::Color playhead = prism::Color(250, 117, 111);
        const float tracksBottom = std::min(m_rect.bottom(),
            m_rect.y + rowHeight * static_cast<float>(1U + m_visible.size()));
        c.fillRect(m_rect, t.field);
        for (std::size_t i = 0; i <= m_visible.size(); ++i) {
            const float y = m_rect.y + static_cast<float>(i) * rowHeight;
            const auto* track = i > 0 ? &m_tracks[m_visible[i - 1U]] : nullptr;
            const bool selected = track && !track->id.empty() && m_selected == track->id;
            c.fillRect({m_rect.x, y, m_rect.w, rowHeight}, i == 0 ? t.header : (i % 2 ? t.panel : t.window));
            c.fillRect({m_rect.x, y, left - m_rect.x, rowHeight}, t.header);
            if (selected) c.fillRect({m_rect.x, y, m_rect.w, rowHeight}, t.highlight.alpha(0.20F));
            float textX = m_rect.x + 9.0F;
            if (track && !track->id.empty()) {
                const float iconX = BranchX(*track);
                const float mid = y + rowHeight * 0.5F;
                if (!track->children.empty() && iconX + 4.0F < left) {
                    const prism::Vec2 closed[]{{iconX - 2.0F, mid - 4.0F}, {iconX + 3.0F, mid},
                                                {iconX - 2.0F, mid + 4.0F}};
                    const prism::Vec2 open[]{{iconX - 4.0F, mid - 2.0F}, {iconX + 4.0F, mid - 2.0F},
                                              {iconX, mid + 3.0F}};
                    c.fillPolygon(track->expanded ? std::span{open} : std::span{closed}, t.textDim);
                }
                textX = iconX + 11.0F;
            }
            if (textX < left - 2.0F) {
                c.textIn(*t.small, {textX, y, left - textX - 3.0F, rowHeight},
                         track ? track->label : "Time (s)", track ? t.textBright : t.textDim);
            }
            c.hline(m_rect.x, m_rect.right(), y + rowHeight - 1.0F, t.border);
        }
        c.vline(left - 1.0F, m_rect.y, tracksBottom, t.border);
        if (width <= 1.0F) return;
        c.pushClip({left, m_rect.y, width + 1.0F, m_rect.h});
        if (length > 0.0) {
            const double target = length / std::max(1.0F, width / 85.0F);
            const double decade = std::pow(10.0, std::floor(std::log10(target)));
            const double unit = target / decade;
            const double step = decade * (unit < 2.0 ? 2.0 : unit < 5.0 ? 5.0 : 10.0);
            const int decimals = step >= 1.0 ? 0 : std::min(6, static_cast<int>(std::ceil(-std::log10(step))));
            const double startTick = std::ceil(m_begin / step) * step;
            for (int i = 0; i < 128; ++i) {
                const double tick = startTick + i * step;
                if (!(tick <= m_end)) break;
                const float at = x(tick);
                c.vline(at, m_rect.y + rowHeight * 0.75F, tracksBottom, t.border);
                const float sub = width * static_cast<float>(step / length) * 0.25F;
                if (sub > 5.0F) for (int minor = 1; minor <= 3; ++minor) {
                    const float tickX = at + static_cast<float>(minor) * sub;
                    if (tickX < right) c.vline(tickX, m_rect.y + rowHeight - 5.0F, m_rect.y + rowHeight, t.border);
                }
                char label[32];
                std::snprintf(label, sizeof(label), "%.*f", decimals, tick);
                c.textIn(*t.small, {at + 4.0F, m_rect.y, 72.0F, rowHeight}, label, t.textDim);
            }
        }
        for (const auto& span : m_spans) {
            const int row = m_rowForTrack[span.track];
            if (row < 0) continue;
            const float at = x(span.start);
            const float y = m_rect.y + static_cast<float>(row + 1) * rowHeight;
            const prism::Color ink = span.accent == 2 ? prism::Color(234, 180, 90) :
                                     span.accent == 1 ? prism::Color(99, 180, 191) : t.textDim;
            if (span.start == span.end && span.accent == 2) {
                const float mid = y + rowHeight * 0.5F;
                const prism::Vec2 diamond[]{{at, mid - 3.0F}, {at + 3.0F, mid}, {at, mid + 3.0F}, {at - 3.0F, mid}};
                c.fillPolygon(diamond, ink);
            } else {
                const float w = std::max(2.0F, x(span.end) - at - 1.0F);
                c.fillRoundRect({at, y + 3.0F, w, rowHeight - 6.0F}, std::min(3.0F, w * 0.3F), ink.alpha(0.34F));
                if (w > 12.0F) c.hline(at + 2.0F, at + w - 2.0F, y + 4.0F, ink.alpha(0.75F));
                if (w > 22.0F && !span.label.empty()) {
                    c.pushClip({at, y, w, rowHeight});
                    c.textIn(*t.small, {at + 6.0F, y, w - 8.0F, rowHeight}, span.label, t.textBright);
                    c.popClip();
                }
            }
        }
        if (!m_spans.empty()) {
            const float head = std::round(left + value() * width);
            c.vline(head, m_rect.y + 2.0F, tracksBottom, playhead);
            // Clamp the timestamp pill to the ruler, never the time cursor itself.
            char label[40];
            std::snprintf(label, sizeof(label), "%.2f s", m_begin + length * value());
            const float pillWidth = t.small->width(label) + 14.0F;
            if (pillWidth < width) {
                const float pillX = std::clamp(head - pillWidth * 0.5F, left, right - pillWidth);
                const prism::Rect pill{pillX, m_rect.y + 2.0F, pillWidth, rowHeight - 6.0F};
                c.fillRoundRect(pill, 4.0F, t.window);
                c.strokeRoundRect(pill, 4.0F, playhead);
                c.textIn(*t.small, pill, label, t.textBright, prism::HAlign::Center);
            }
        }
        c.popClip();
        if (focused()) c.strokeRect(m_rect, t.highlight);
    }
    bool onMouseDown(const prism::MouseEvent& e) override {
        if (e.pos.x >= Left()) return Right() > Left() && Slider::onMouseDown(Translate(e));
        if (e.button != prism::MouseButton::Left || e.pos.y < m_rect.y + RowHeight()) return false;
        const auto row = static_cast<std::size_t>((e.pos.y - m_rect.y) / RowHeight()) - 1U;
        if (row >= m_visible.size()) return false;
        const auto index = m_visible[row];
        auto& track = m_tracks[index];
        if (track.id.empty()) return false; // flat v2 gutter stays inert
        if (!track.children.empty() && (e.pos.x <= BranchX(track) + 8.0F || e.clicks > 1)) {
            track.expanded = !track.expanded;
            RebuildRows();
        }
        m_selected = track.id;
        invalidate();
        if (onTrackSelected) {
            const std::string stableId = track.id;
            onTrackSelected(static_cast<int>(index), stableId);
        }
        return true;
    }
    bool onMouseMove(const prism::MouseEvent& e) override { return Slider::onMouseMove(Translate(e)); }

private:
    void RebuildRows() {
        const std::size_t oldSize = m_visible.size();
        m_visible.clear();
        m_rowForTrack.assign(m_tracks.size(), -1);
        const auto add = [&](const auto& self, const std::size_t index) -> void {
            m_rowForTrack[index] = static_cast<int>(m_visible.size());
            m_visible.push_back(index);
            if (m_tracks[index].expanded) {
                for (const auto child : m_tracks[index].children) self(self, child);
            }
        };
        for (const auto root : m_roots) add(add, root);
        if (oldSize != m_visible.size()) relayout();
        invalidate();
    }
    [[nodiscard]] float BranchX(const Track& track) const {
        return m_rect.x + 12.0F + static_cast<float>(std::min(9U, track.depth)) * 12.0F;
    }
    [[nodiscard]] float Left() const { return m_rect.x + std::min(m_hierarchy ? 208.0F : 156.0F, m_rect.w * 0.40F); }
    [[nodiscard]] float Right() const { return m_rect.right() - 4.0F; }
    [[nodiscard]] static float RowHeight() { return std::max(24.0F, prism::theme().controlH); }
    [[nodiscard]] prism::MouseEvent Translate(prism::MouseEvent e) const {
        const float fraction = std::clamp((e.pos.x - Left()) / std::max(1.0F, Right() - Left()), 0.0F, 1.0F);
        e.pos.x = m_rect.x + 2.0F + fraction * std::max(1.0F, m_rect.w - 4.0F);
        return e;
    }
    double m_begin = 0.0, m_end = 0.0;
    std::vector<Track> m_tracks;
    std::vector<std::size_t> m_roots, m_visible;
    std::vector<int> m_rowForTrack;
    std::vector<Span> m_spans;
    std::string m_selected;
    bool m_hierarchy = false;
};

/// What a widget answers to: the plugin's callbacks. The widget's own events hold it, so they keep firing after the
/// plugin released its handle, and stop (silently) once the plugin unloads.
struct Listeners final {
    AeWidget id = 0U;
    Alive alive;
    std::map<AeEventKind, std::pair<AeUiCallback, void*>> callbacks;
    AeUiCellTextFn cellText = nullptr;
    void* cellUser = nullptr;
    std::vector<std::pair<void (*)(void*), void*>> destroyHandlers;

    Listeners() = default;
    Listeners(const Listeners&) = delete;
    Listeners& operator=(const Listeners&) = delete;
    /// The widget is gone: what the plugin's callbacks pointed at can go too (unless the plugin is, and with it its code).
    ~Listeners() {
        if (Live()) {
            for (const auto& [destroy, user] : destroyHandlers) {
                destroy(user);
            }
        }
    }

    [[nodiscard]] bool Live() const noexcept {
        return alive && alive->load();
    }
};

struct Entry final {
    AeWidgetKind kind = 0;
    prism::Ref<prism::Widget> widget;
    std::shared_ptr<Listeners> listeners;
    std::string items;
    bool columnsSet = false;
    std::pair<float, float> minSize{0.0F, 0.0F};
};

/// One plugin's widgets.
struct PluginUi final {
    Alive alive = std::make_shared<std::atomic<bool>>(true);
    std::unordered_map<AeWidget, Entry> entries;
};

std::unordered_map<Plugins::PluginHostContext*, std::shared_ptr<PluginUi>>& Uis() {
    static std::unordered_map<Plugins::PluginHostContext*, std::shared_ptr<PluginUi>> uis;
    return uis;
}

AeWidget g_nextHandle = 1U;

bool OnUiThread() noexcept {
    const std::thread::id bound = BoundUiThread();
    return bound == std::thread::id{} || bound == std::this_thread::get_id();
}

std::shared_ptr<PluginUi> UiOf(const AeHost* host) {
    Plugins::PluginHostContext* const context = Plugins::PluginHostContext::From(host);
    if (context == nullptr || context->IsShuttingDown() || !context->HasCapability(AE_CAPABILITY_EDITOR_UI)) {
        return nullptr;
    }
    auto& uis = Uis();
    const auto found = uis.find(context);
    if (found != uis.end()) {
        return found->second;
    }
    auto ui = std::make_shared<PluginUi>();
    // The plugin's widgets stop answering it before its library goes.
    context->OnUnload([context, alive = ui->alive] {
        alive->store(false);
        Uis().erase(context);
    });
    uis.emplace(context, ui);
    return ui;
}

Entry* Find(PluginUi& ui, const AeWidget handle) {
    const auto it = ui.entries.find(handle);
    return it == ui.entries.end() ? nullptr : &it->second;
}

template <class T>
T* As(Entry* entry) {
    return entry == nullptr ? nullptr : dynamic_cast<T*>(entry->widget.get());
}

std::string Safe(const char* text) {
    return text != nullptr ? std::string(text) : std::string();
}

std::uint32_t CopyOut(const std::string& text, char* buffer, const std::uint32_t capacity) {
    const std::uint32_t needed = static_cast<std::uint32_t>(text.size() + 1U);
    if (buffer != nullptr && capacity > 0U) {
        const std::uint32_t count = std::min<std::uint32_t>(capacity - 1U, static_cast<std::uint32_t>(text.size()));
        std::memcpy(buffer, text.data(), count);
        buffer[count] = '\0';
    }
    return needed;
}

std::vector<std::string> SplitLines(const std::string& text) {
    std::vector<std::string> out;
    if (text.empty()) {
        return out;
    }
    std::size_t start = 0U;
    for (;;) {
        const std::size_t end = text.find('\n', start);
        out.push_back(text.substr(start, end == std::string::npos ? std::string::npos : end - start));
        if (end == std::string::npos) {
            break;
        }
        start = end + 1U;
    }
    return out;
}

// ---------------------------------------------------------------- names

} // namespace

prism::Icon IconNamed(const std::string& name) {
    static const std::unordered_map<std::string, prism::Icon> kIcons{
        {"close", prism::Icon::Close},       {"plus", prism::Icon::Plus},         {"minus", prism::Icon::Minus},
        {"check", prism::Icon::Check},       {"search", prism::Icon::Search},     {"eye", prism::Icon::Eye},
        {"folder", prism::Icon::Folder},     {"file", prism::Icon::File},         {"play", prism::Icon::Play},
        {"pause", prism::Icon::Pause},       {"stop", prism::Icon::Stop},         {"undo", prism::Icon::Undo},
        {"redo", prism::Icon::Redo},         {"save", prism::Icon::Save},         {"open", prism::Icon::Open},
        {"settings", prism::Icon::Settings}, {"trash", prism::Icon::Trash},       {"copy", prism::Icon::Copy},
        {"paste", prism::Icon::Paste},       {"info", prism::Icon::Info},         {"warning", prism::Icon::Warning},
        {"error", prism::Icon::Error},       {"filter", prism::Icon::Filter},     {"refresh", prism::Icon::Refresh},
        {"duplicate", prism::Icon::Duplicate}, {"compile", prism::Icon::Compile}, {"skeleton", prism::Icon::Skeleton},
        {"anim_clip", prism::Icon::AnimClip}, {"anim_library", prism::Icon::AnimLibrary},
        {"pose_database", prism::Icon::PoseDatabase}, {"pose_router", prism::Icon::PoseRouter}, {"pose_traversal", prism::Icon::PoseTraversal}, {"pose_environment", prism::Icon::PoseEnvironment}, {"layers", prism::Icon::Layers}, {"dots", prism::Icon::Dots},
        {"skip_start", prism::Icon::SkipStart}, {"skip_end", prism::Icon::SkipEnd},
    };
    const auto it = kIcons.find(name);
    return it == kIcons.end() ? prism::Icon::None : it->second;
}

namespace {

bool ColorNamed(const std::string& name, prism::Color prism::Theme::*& role) {
    static const std::unordered_map<std::string, prism::Color prism::Theme::*> kColors{
        {"text", &prism::Theme::text},       {"dim", &prism::Theme::textDim},   {"disabled", &prism::Theme::textDisabled},
        {"bright", &prism::Theme::textBright}, {"accent", &prism::Theme::accent}, {"error", &prism::Theme::error},
        {"warning", &prism::Theme::warning}, {"success", &prism::Theme::success}, {"info", &prism::Theme::info},
    };
    const auto it = kColors.find(name);
    if (it == kColors.end()) {
        return false;
    }
    role = it->second;
    return true;
}

bool FontNamed(const std::string& name, prism::FontRole& font) {
    if (name == "regular") {
        font = prism::FontRole::Regular;
    } else if (name == "small") {
        font = prism::FontRole::Small;
    } else if (name == "semibold") {
        font = prism::FontRole::Semibold;
    } else if (name == "medium") {
        font = prism::FontRole::Medium;
    } else if (name == "mono") {
        font = prism::FontRole::Mono;
    } else {
        return false;
    }
    return true;
}

prism::HAlign HAlignOf(const int32_t align) {
    switch (align) {
    case AE_ALIGN_START:
        return prism::HAlign::Left;
    case AE_ALIGN_CENTER:
        return prism::HAlign::Center;
    case AE_ALIGN_END:
        return prism::HAlign::Right;
    default:
        return prism::HAlign::Fill;
    }
}

prism::VAlign VAlignOf(const int32_t align) {
    switch (align) {
    case AE_ALIGN_START:
        return prism::VAlign::Top;
    case AE_ALIGN_CENTER:
        return prism::VAlign::Center;
    case AE_ALIGN_END:
        return prism::VAlign::Bottom;
    default:
        return prism::VAlign::Fill;
    }
}

// ---------------------------------------------------------------- events

/// Calls the plugin's callback for `kind`, if it listens and is still loaded. The callback is copied first: it may
/// change the listeners (or release the widget) while it runs.
void Fire(const std::shared_ptr<Listeners>& listeners, AeUiEvent event) {
    if (!listeners->Live()) {
        return;
    }
    const auto it = listeners->callbacks.find(event.kind);
    if (it == listeners->callbacks.end() || it->second.first == nullptr) {
        return;
    }
    const auto [callback, user] = it->second;
    event.structSize = sizeof(AeUiEvent);
    event.widget = listeners->id;
    callback(user, &event);
}

AeUiEvent Event(const AeEventKind kind) {
    AeUiEvent event{};
    event.kind = kind;
    event.row = -1;
    event.column = -1;
    return event;
}

void WireEvents(const std::shared_ptr<Listeners>& listeners, prism::Widget& widget) {
    if (auto* button = dynamic_cast<prism::Button*>(&widget)) {
        button->onClick = [listeners] { Fire(listeners, Event(AE_EVENT_CLICK)); };
        button->onToggle = [listeners](const bool on) {
            AeUiEvent event = Event(AE_EVENT_CHANGED);
            event.value = on ? 1.0F : 0.0F;
            Fire(listeners, event);
        };
    } else if (auto* input = dynamic_cast<prism::TextInput*>(&widget)) {
        input->onChanged = [listeners](const std::string& text) {
            AeUiEvent event = Event(AE_EVENT_CHANGED);
            event.text = text.c_str();
            Fire(listeners, event);
        };
        const auto commit = [listeners](const std::string& text) {
            AeUiEvent event = Event(AE_EVENT_COMMIT);
            event.text = text.c_str();
            Fire(listeners, event);
        };
        input->onCommit = commit;
        // Focus lost commits what the field holds.
        input->onBlur = [commit, field = std::weak_ptr<prism::Widget>(widget.shared_from_this())] {
            if (const auto strong = field.lock()) {
                if (const auto* input = dynamic_cast<const prism::TextInput*>(strong.get())) {
                    commit(input->text());
                }
            }
        };
    } else if (auto* check = dynamic_cast<prism::CheckBox*>(&widget)) {
        check->onChange = [listeners](const bool on) {
            AeUiEvent event = Event(AE_EVENT_CHANGED);
            event.value = on ? 1.0F : 0.0F;
            Fire(listeners, event);
        };
    } else if (auto* combo = dynamic_cast<prism::ComboBox*>(&widget)) {
        combo->onChange = [listeners](const int index) {
            AeUiEvent event = Event(AE_EVENT_CHANGED);
            event.row = index;
            Fire(listeners, event);
        };
    } else if (auto* segmented = dynamic_cast<prism::Segmented*>(&widget)) {
        segmented->onSelect = [listeners](const int index) {
            AeUiEvent event = Event(AE_EVENT_CHANGED);
            event.row = index;
            Fire(listeners, event);
        };
    } else if (auto* slider = dynamic_cast<prism::Slider*>(&widget)) {
        if (auto* timeline = dynamic_cast<TrackTimeline*>(slider)) {
            timeline->onTrackSelected = [listeners](const int row, const std::string& id) {
                AeUiEvent event = Event(AE_EVENT_SELECT);
                event.row = row;
                event.text = id.c_str();
                Fire(listeners, event);
            };
        }
        slider->onChange = [listeners](const float value) {
            AeUiEvent event = Event(AE_EVENT_CHANGED);
            event.value = value;
            Fire(listeners, event);
        };
        slider->onCommit = [listeners](const float value) {
            AeUiEvent event = Event(AE_EVENT_COMMIT);
            event.value = value;
            Fire(listeners, event);
        };
    } else if (auto* table = dynamic_cast<prism::TableView*>(&widget)) {
        table->onSelect = [listeners](const std::vector<int>&) { Fire(listeners, Event(AE_EVENT_SELECT)); };
        table->onActivate = [listeners, view = table](const int row) {
            AeUiEvent event = Event(AE_EVENT_ACTIVATE);
            event.row = row;
            event.column = view->pressedColumn();
            Fire(listeners, event);
        };
        table->onContext = [listeners, view = table](const int row, const prism::Vec2 at) {
            AeUiEvent event = Event(AE_EVENT_CONTEXT);
            event.row = row;
            event.column = view->pressedColumn();
            event.x = at.x;
            event.y = at.y;
            Fire(listeners, event);
        };
        table->onCellClick = [listeners](const int row, const int column, const prism::Vec2 at) {
            AeUiEvent event = Event(AE_EVENT_CELL);
            event.row = row;
            event.column = column;
            event.x = at.x;
            event.y = at.y;
            Fire(listeners, event);
        };
        table->cellText = [listeners](const int row, const int column) -> std::string {
            if (!listeners->Live() || listeners->cellText == nullptr) {
                return {};
            }
            std::string text(128U, '\0');
            const std::uint32_t needed = listeners->cellText(listeners->cellUser, row, column, text.data(),
                                                             static_cast<std::uint32_t>(text.size()));
            if (needed > text.size()) {
                text.assign(needed, '\0');
                listeners->cellText(listeners->cellUser, row, column, text.data(), static_cast<std::uint32_t>(text.size()));
            }
            text.resize(std::strlen(text.c_str()));
            return text;
        };
    }
}

bool EventFits(const AeWidgetKind kind, const AeEventKind event) {
    switch (kind) {
    case AE_WIDGET_BUTTON:
    case AE_WIDGET_TOOL_BUTTON:
        return event == AE_EVENT_CLICK || event == AE_EVENT_CHANGED;
    case AE_WIDGET_TEXT_INPUT:
    case AE_WIDGET_SLIDER:
        return event == AE_EVENT_CHANGED || event == AE_EVENT_COMMIT;
    case AE_WIDGET_TIMELINE:
        return event == AE_EVENT_CHANGED || event == AE_EVENT_COMMIT || event == AE_EVENT_SELECT;
    case AE_WIDGET_CHECKBOX:
    case AE_WIDGET_COMBO:
    case AE_WIDGET_SEGMENTED:
        return event == AE_EVENT_CHANGED;
    case AE_WIDGET_TABLE:
        return event == AE_EVENT_SELECT || event == AE_EVENT_ACTIVATE || event == AE_EVENT_CONTEXT || event == AE_EVENT_CELL;
    default:
        return false;
    }
}

// ---------------------------------------------------------------- widgets

prism::Ref<prism::Widget> MakeWidget(const AeWidgetKind kind) {
    switch (kind) {
    case AE_WIDGET_VBOX:
        return prism::vbox();
    case AE_WIDGET_HBOX:
        return prism::hbox();
    case AE_WIDGET_PANEL: {
        auto panel = prism::make<prism::Border>();
        panel->setBackground(&prism::Theme::panel).setBorder(&prism::Theme::border);
        return panel;
    }
    case AE_WIDGET_SPLITTER_H:
        return prism::make<prism::Splitter>(prism::Orientation::Horizontal);
    case AE_WIDGET_SPLITTER_V:
        return prism::make<prism::Splitter>(prism::Orientation::Vertical);
    case AE_WIDGET_SCROLL:
        return prism::make<prism::ScrollBox>();
    case AE_WIDGET_LABEL:
        return prism::make<prism::Label>();
    case AE_WIDGET_BUTTON:
        return prism::make<prism::Button>();
    case AE_WIDGET_TOOL_BUTTON:
        return prism::make<prism::Button>("", prism::Icon::None, prism::ButtonStyle::Toolbar);
    case AE_WIDGET_TEXT_INPUT:
        return prism::make<prism::TextInput>();
    case AE_WIDGET_CHECKBOX:
        return prism::make<prism::CheckBox>();
    case AE_WIDGET_COMBO:
        return prism::make<prism::ComboBox>();
    case AE_WIDGET_SLIDER:
        return prism::make<prism::Slider>(0.0F, 1.0F, 0.0F);
    case AE_WIDGET_PROGRESS:
        return prism::make<prism::ProgressBar>();
    case AE_WIDGET_TIMELINE:
        return prism::make<TrackTimeline>();
    case AE_WIDGET_SEPARATOR:
        return prism::make<prism::Separator>(prism::Orientation::Horizontal);
    case AE_WIDGET_SEGMENTED:
        return prism::make<prism::Segmented>();
    case AE_WIDGET_TABLE:
        return prism::make<prism::TableView>();
    case AE_WIDGET_STACK:
        return prism::make<prism::StackSwitcher>();
    default:
        return nullptr;
    }
}

AeWidget Create(const AeHost* host, const AeWidgetKind kind) {
    const auto ui = UiOf(host);
    if (!ui || !OnUiThread()) {
        return 0U;
    }
    prism::Ref<prism::Widget> widget = MakeWidget(kind);
    if (!widget) {
        return 0U;
    }
    Entry entry;
    entry.kind = kind;
    entry.widget = std::move(widget);
    entry.listeners = std::make_shared<Listeners>();
    entry.listeners->alive = ui->alive;
    entry.listeners->id = g_nextHandle++;
    WireEvents(entry.listeners, *entry.widget);
    const AeWidget handle = entry.listeners->id;
    ui->entries.emplace(handle, std::move(entry));
    return handle;
}

void Release(const AeHost* host, const AeWidget handle) {
    if (const auto ui = UiOf(host)) {
        ui->entries.erase(handle);
    }
}

prism::Slot SlotOf(const AeSlot* slot) {
    prism::Slot out;
    if (slot != nullptr && slot->structSize >= sizeof(AeSlot)) {
        out.fill = std::max(0.0F, slot->stretch);
        out.pad = prism::Margin(slot->marginLeft, slot->marginTop, slot->marginRight, slot->marginBottom);
        out.h = HAlignOf(slot->halign);
        out.v = VAlignOf(slot->valign);
    }
    return out;
}

AeResult Add(const AeHost* host, const AeWidget parentHandle, const AeWidget childHandle, const AeSlot* slot) {
    const auto ui = UiOf(host);
    if (!ui || !OnUiThread()) {
        return AE_ERR_DENIED;
    }
    Entry* const parent = Find(*ui, parentHandle);
    Entry* const child = Find(*ui, childHandle);
    if (parent == nullptr || child == nullptr || parentHandle == childHandle) {
        return AE_ERR_NOT_FOUND;
    }
    // A widget cannot go inside itself or its own descendant.
    if (parent->widget->isDescendantOf(child->widget.get())) {
        return AE_ERR_INVALID_ARGUMENT;
    }
    const prism::Slot placed = SlotOf(slot);
    prism::Widget& widget = *child->widget;
    switch (parent->kind) {
    case AE_WIDGET_VBOX:
    case AE_WIDGET_HBOX:
        if (auto* separator = dynamic_cast<prism::Separator*>(&widget)) {
            separator->setOrientation(parent->kind == AE_WIDGET_HBOX ? prism::Orientation::Vertical
                                                                      : prism::Orientation::Horizontal);
        }
        static_cast<prism::Box*>(parent->widget.get())->add(child->widget, placed);
        return AE_OK;
    case AE_WIDGET_PANEL:
        static_cast<prism::Border*>(parent->widget.get())->setChild(child->widget, placed);
        return AE_OK;
    case AE_WIDGET_SCROLL:
        static_cast<prism::ScrollBox*>(parent->widget.get())->setContent(child->widget);
        return AE_OK;
    case AE_WIDGET_STACK:
        static_cast<prism::StackSwitcher*>(parent->widget.get())->addPage(child->widget);
        return AE_OK;
    case AE_WIDGET_SPLITTER_H:
    case AE_WIDGET_SPLITTER_V: {
        auto* splitter = static_cast<prism::Splitter*>(parent->widget.get());
        prism::Splitter::Pane pane;
        const float size = slot != nullptr ? slot->paneSize : 0.0F;
        // Exactly one pane flexes: the first that names no size.
        bool hasFlex = false;
        for (int i = 0; i < splitter->paneCount(); ++i) {
            hasFlex = hasFlex || splitter->paneAt(i)->flex;
        }
        pane.flex = size <= 0.0F && !hasFlex;
        pane.size = size > 0.0F ? size : 200.0F;
        if (slot != nullptr && slot->paneMinSize > 0.0F) {
            pane.minSize = slot->paneMinSize;
        }
        splitter->add(child->widget, pane);
        return AE_OK;
    }
    default:
        return AE_ERR_UNSUPPORTED;
    }
}

AeResult Clear(const AeHost* host, const AeWidget parentHandle) {
    const auto ui = UiOf(host);
    if (!ui || !OnUiThread()) {
        return AE_ERR_DENIED;
    }
    Entry* const parent = Find(*ui, parentHandle);
    if (parent == nullptr) {
        return AE_ERR_NOT_FOUND;
    }
    switch (parent->kind) {
    case AE_WIDGET_VBOX:
    case AE_WIDGET_HBOX:
    case AE_WIDGET_PANEL:
    case AE_WIDGET_STACK:
        parent->widget->clearChildren();
        return AE_OK;
    case AE_WIDGET_SCROLL:
        static_cast<prism::ScrollBox*>(parent->widget.get())->setContent(nullptr);
        return AE_OK;
    case AE_WIDGET_SPLITTER_H:
    case AE_WIDGET_SPLITTER_V: {
        const std::vector<prism::Ref<prism::Widget>> kids = parent->widget->children();
        for (const prism::Ref<prism::Widget>& kid : kids) {
            parent->widget->removeChild(kid.get());
        }
        return AE_OK;
    }
    default:
        return AE_ERR_UNSUPPORTED;
    }
}

// ---------------------------------------------------------------- properties

AeResult SetText(const AeHost* host, const AeWidget handle, const AeTextProp prop, const char* text) {
    const auto ui = UiOf(host);
    if (!ui || !OnUiThread()) {
        return AE_ERR_DENIED;
    }
    Entry* const entry = Find(*ui, handle);
    if (entry == nullptr) {
        return AE_ERR_NOT_FOUND;
    }
    const std::string value = Safe(text);
    prism::Widget& widget = *entry->widget;
    switch (prop) {
    case AE_TEXT_VALUE:
        if (auto* label = dynamic_cast<prism::Label*>(&widget)) {
            label->setText(value);
        } else if (auto* button = dynamic_cast<prism::Button*>(&widget)) {
            button->setText(value);
        } else if (auto* input = dynamic_cast<prism::TextInput*>(&widget)) {
            input->setText(value);
        } else if (auto* check = dynamic_cast<prism::CheckBox*>(&widget)) {
            check->setLabel(value);
        } else {
            return AE_ERR_UNSUPPORTED;
        }
        return AE_OK;
    case AE_TEXT_PLACEHOLDER:
        if (auto* input = dynamic_cast<prism::TextInput*>(&widget)) {
            input->setPlaceholder(value);
            return AE_OK;
        }
        return AE_ERR_UNSUPPORTED;
    case AE_TEXT_TOOLTIP:
        widget.setTooltip(value);
        return AE_OK;
    case AE_TEXT_ICON: {
        auto* button = dynamic_cast<prism::Button*>(&widget);
        if (button == nullptr) {
            return AE_ERR_UNSUPPORTED;
        }
        const prism::Icon icon = IconNamed(value);
        if (icon == prism::Icon::None && !value.empty()) {
            return AE_ERR_NOT_FOUND;
        }
        button->setIcon(icon);
        return AE_OK;
    }
    case AE_TEXT_ITEMS: {
        const std::vector<std::string> items = SplitLines(value);
        if (auto* combo = dynamic_cast<prism::ComboBox*>(&widget)) {
            combo->setItems(items);
        } else if (auto* segmented = dynamic_cast<prism::Segmented*>(&widget)) {
            const int selected = segmented->selected();
            segmented->clear();
            for (const std::string& item : items) {
                segmented->add(item);
            }
            segmented->setSelected(items.empty() ? 0 : std::min<int>(selected, static_cast<int>(items.size()) - 1));
        } else {
            return AE_ERR_UNSUPPORTED;
        }
        entry->items = value;
        return AE_OK;
    }
    case AE_TEXT_FONT: {
        prism::FontRole font{};
        if (!FontNamed(value, font)) {
            return AE_ERR_NOT_FOUND;
        }
        if (auto* label = dynamic_cast<prism::Label*>(&widget)) {
            label->setFont(font);
        } else if (auto* input = dynamic_cast<prism::TextInput*>(&widget)) {
            input->setFont(font);
        } else {
            return AE_ERR_UNSUPPORTED;
        }
        return AE_OK;
    }
    case AE_TEXT_COLOR: {
        prism::Color prism::Theme::* role = nullptr;
        if (!ColorNamed(value, role)) {
            return AE_ERR_NOT_FOUND;
        }
        if (auto* label = dynamic_cast<prism::Label*>(&widget)) {
            label->setColor(role);
            return AE_OK;
        }
        return AE_ERR_UNSUPPORTED;
    }
    default:
        return AE_ERR_INVALID_ARGUMENT;
    }
}

std::uint32_t GetText(const AeHost* host, const AeWidget handle, const AeTextProp prop, char* buffer,
                      const std::uint32_t capacity) {
    const auto ui = UiOf(host);
    if (!ui || !OnUiThread()) {
        return 0U;
    }
    Entry* const entry = Find(*ui, handle);
    if (entry == nullptr) {
        return 0U;
    }
    const prism::Widget& widget = *entry->widget;
    switch (prop) {
    case AE_TEXT_VALUE:
        if (const auto* label = dynamic_cast<const prism::Label*>(&widget)) {
            return CopyOut(label->text(), buffer, capacity);
        }
        if (const auto* button = dynamic_cast<const prism::Button*>(&widget)) {
            return CopyOut(button->text(), buffer, capacity);
        }
        if (const auto* input = dynamic_cast<const prism::TextInput*>(&widget)) {
            return CopyOut(input->text(), buffer, capacity);
        }
        if (const auto* check = dynamic_cast<const prism::CheckBox*>(&widget)) {
            return CopyOut(check->label(), buffer, capacity);
        }
        return 0U;
    case AE_TEXT_PLACEHOLDER:
        if (const auto* input = dynamic_cast<const prism::TextInput*>(&widget)) {
            return CopyOut(input->placeholder(), buffer, capacity);
        }
        return 0U;
    case AE_TEXT_TOOLTIP:
        return widget.tooltip().empty() ? 0U : CopyOut(widget.tooltip(), buffer, capacity);
    case AE_TEXT_ITEMS:
        return entry->items.empty() ? 0U : CopyOut(entry->items, buffer, capacity);
    default:
        return 0U;
    }
}

AeResult SetNumber(const AeHost* host, const AeWidget handle, const AeNumberProp prop, const double value) {
    const auto ui = UiOf(host);
    if (!ui || !OnUiThread()) {
        return AE_ERR_DENIED;
    }
    Entry* const entry = Find(*ui, handle);
    if (entry == nullptr) {
        return AE_ERR_NOT_FOUND;
    }
    prism::Widget& widget = *entry->widget;
    const float number = static_cast<float>(value);
    switch (prop) {
    case AE_NUM_VALUE:
        if (auto* slider = dynamic_cast<prism::Slider*>(&widget)) {
            slider->setValue(number);
        } else if (auto* progress = dynamic_cast<prism::ProgressBar*>(&widget)) {
            progress->setValue(number);
        } else {
            return AE_ERR_UNSUPPORTED;
        }
        return AE_OK;
    case AE_NUM_MIN:
    case AE_NUM_MAX:
        if (auto* slider = dynamic_cast<prism::Slider*>(&widget)) {
            slider->setRange(prop == AE_NUM_MIN ? number : slider->min(), prop == AE_NUM_MAX ? number : slider->max());
            return AE_OK;
        }
        return AE_ERR_UNSUPPORTED;
    case AE_NUM_CHECKED:
        if (auto* check = dynamic_cast<prism::CheckBox*>(&widget)) {
            check->setChecked(value != 0.0);
        } else if (auto* button = dynamic_cast<prism::Button*>(&widget)) {
            button->setCheckable(true);
            button->setChecked(value != 0.0);
        } else {
            return AE_ERR_UNSUPPORTED;
        }
        return AE_OK;
    case AE_NUM_ENABLED:
        widget.setEnabled(value != 0.0);
        return AE_OK;
    case AE_NUM_VISIBLE:
        widget.setVisible(value != 0.0);
        return AE_OK;
    case AE_NUM_SELECTED: {
        const int index = static_cast<int>(value);
        if (auto* combo = dynamic_cast<prism::ComboBox*>(&widget)) {
            combo->setSelected(index);
        } else if (auto* segmented = dynamic_cast<prism::Segmented*>(&widget)) {
            segmented->setSelected(index);
        } else if (auto* stack = dynamic_cast<prism::StackSwitcher*>(&widget)) {
            stack->setActiveIndex(index);
        } else {
            return AE_ERR_UNSUPPORTED;
        }
        return AE_OK;
    }
    case AE_NUM_SPACING:
        if (auto* box = dynamic_cast<prism::Box*>(&widget)) {
            box->setSpacing(number);
            return AE_OK;
        }
        return AE_ERR_UNSUPPORTED;
    case AE_NUM_PADDING:
        if (auto* box = dynamic_cast<prism::Box*>(&widget)) {
            box->setPadding(prism::Margin(number));
        } else if (auto* panel = dynamic_cast<prism::Border*>(&widget)) {
            panel->setPadding(prism::Margin(number));
        } else {
            return AE_ERR_UNSUPPORTED;
        }
        return AE_OK;
    case AE_NUM_ROWS:
        if (auto* table = dynamic_cast<prism::TableView*>(&widget)) {
            table->setRowCount(std::max(0, static_cast<int>(value)));
            return AE_OK;
        }
        return AE_ERR_UNSUPPORTED;
    case AE_NUM_SORTABLE:
        if (auto* table = dynamic_cast<prism::TableView*>(&widget)) {
            for (int column = 0; column < table->columnCount(); ++column) {
                table->column(column).sortable = number != 0.0;
            }
            if (number == 0.0) {
                table->sortBy(-1, prism::SortState::None);
            }
            return AE_OK;
        }
        return AE_ERR_UNSUPPORTED;
    case AE_NUM_FIXED_WIDTH:
        widget.setFixedWidth(number);
        return AE_OK;
    case AE_NUM_FIXED_HEIGHT:
        widget.setFixedHeight(number);
        return AE_OK;
    case AE_NUM_MIN_WIDTH:
    case AE_NUM_MIN_HEIGHT: {
        // setMinSize takes both axes: the other one keeps what the plugin set before.
        auto& sizes = entry->minSize;
        (prop == AE_NUM_MIN_WIDTH ? sizes.first : sizes.second) = number;
        widget.setMinSize(sizes.first, sizes.second);
        return AE_OK;
    }
    case AE_NUM_STYLE:
        if (auto* button = dynamic_cast<prism::Button*>(&widget)) {
            if (value < 0.0 || value > 3.0) {
                return AE_ERR_INVALID_ARGUMENT;
            }
            button->setStyle(static_cast<prism::ButtonStyle>(static_cast<int>(value)));
            return AE_OK;
        }
        return AE_ERR_UNSUPPORTED;
    default:
        return AE_ERR_INVALID_ARGUMENT;
    }
}

AeResult GetNumber(const AeHost* host, const AeWidget handle, const AeNumberProp prop, double* value) {
    const auto ui = UiOf(host);
    if (!ui || !OnUiThread()) {
        return AE_ERR_DENIED;
    }
    Entry* const entry = Find(*ui, handle);
    if (entry == nullptr) {
        return AE_ERR_NOT_FOUND;
    }
    if (value == nullptr) {
        return AE_ERR_INVALID_ARGUMENT;
    }
    prism::Widget& widget = *entry->widget;
    switch (prop) {
    case AE_NUM_VALUE:
        if (auto* slider = dynamic_cast<prism::Slider*>(&widget)) {
            *value = slider->value();
            return AE_OK;
        }
        return AE_ERR_UNSUPPORTED;
    case AE_NUM_MIN:
    case AE_NUM_MAX:
        if (auto* slider = dynamic_cast<prism::Slider*>(&widget)) {
            *value = prop == AE_NUM_MIN ? slider->min() : slider->max();
            return AE_OK;
        }
        return AE_ERR_UNSUPPORTED;
    case AE_NUM_CHECKED:
        if (auto* check = dynamic_cast<prism::CheckBox*>(&widget)) {
            *value = check->checked() ? 1.0 : 0.0;
        } else if (auto* button = dynamic_cast<prism::Button*>(&widget)) {
            *value = button->checked() ? 1.0 : 0.0;
        } else {
            return AE_ERR_UNSUPPORTED;
        }
        return AE_OK;
    case AE_NUM_ENABLED:
        *value = widget.enabled() ? 1.0 : 0.0;
        return AE_OK;
    case AE_NUM_VISIBLE:
        *value = widget.visible() ? 1.0 : 0.0;
        return AE_OK;
    case AE_NUM_SELECTED:
        if (auto* combo = dynamic_cast<prism::ComboBox*>(&widget)) {
            *value = combo->selected();
        } else if (auto* segmented = dynamic_cast<prism::Segmented*>(&widget)) {
            *value = segmented->selected();
        } else if (auto* stack = dynamic_cast<prism::StackSwitcher*>(&widget)) {
            *value = stack->activeIndex();
        } else {
            return AE_ERR_UNSUPPORTED;
        }
        return AE_OK;
    case AE_NUM_ROWS:
        if (auto* table = dynamic_cast<prism::TableView*>(&widget)) {
            *value = table->rowCount();
            return AE_OK;
        }
        return AE_ERR_UNSUPPORTED;
    default:
        return AE_ERR_UNSUPPORTED;
    }
}

AeResult SetCallback(const AeHost* host, const AeWidget handle, const AeEventKind kind, const AeUiCallback callback,
                     void* user) {
    const auto ui = UiOf(host);
    if (!ui || !OnUiThread()) {
        return AE_ERR_DENIED;
    }
    Entry* const entry = Find(*ui, handle);
    if (entry == nullptr) {
        return AE_ERR_NOT_FOUND;
    }
    if (!EventFits(entry->kind, kind)) {
        return AE_ERR_UNSUPPORTED;
    }
    if (callback == nullptr) {
        entry->listeners->callbacks.erase(kind);
    } else {
        entry->listeners->callbacks[kind] = {callback, user};
    }
    return AE_OK;
}

AeResult AddDestroyHandler(const AeHost* host, const AeWidget handle, void (*destroy)(void*), void* user) {
    const auto ui = UiOf(host);
    if (!ui || !OnUiThread()) {
        return AE_ERR_DENIED;
    }
    Entry* const entry = Find(*ui, handle);
    if (entry == nullptr) {
        return AE_ERR_NOT_FOUND;
    }
    if (destroy == nullptr) {
        return AE_ERR_INVALID_ARGUMENT;
    }
    entry->listeners->destroyHandlers.emplace_back(destroy, user);
    return AE_OK;
}

// ---------------------------------------------------------------- tables

AeResult TableSetColumns(const AeHost* host, const AeWidget handle, const AeUiColumn* columns, const std::uint32_t count) {
    const auto ui = UiOf(host);
    if (!ui || !OnUiThread()) {
        return AE_ERR_DENIED;
    }
    Entry* const entry = Find(*ui, handle);
    auto* const table = As<prism::TableView>(entry);
    if (table == nullptr) {
        return AE_ERR_NOT_FOUND;
    }
    if (columns == nullptr || count == 0U) {
        return AE_ERR_INVALID_ARGUMENT;
    }
    // The table keeps its columns for its life (the user's widths and order with them): they are set once.
    if (entry->columnsSet) {
        return AE_ERR_BUSY;
    }
    for (std::uint32_t i = 0U; i < count; ++i) {
        if (columns[i].structSize < sizeof(AeUiColumn)) {
            return AE_ERR_INVALID_ARGUMENT;
        }
    }
    for (std::uint32_t i = 0U; i < count; ++i) {
        prism::TableColumn column;
        column.id = Safe(columns[i].id);
        column.title = Safe(columns[i].title);
        if (columns[i].width > 0.0F) {
            column.width = columns[i].width;
        }
        if (columns[i].minWidth > 0.0F) {
            column.minWidth = columns[i].minWidth;
        }
        column.align = columns[i].halign == AE_ALIGN_CENTER ? prism::HAlign::Center : prism::HAlign::Left;
        table->addColumn(std::move(column));
    }
    entry->columnsSet = true;
    return AE_OK;
}

AeResult TableSetCellText(const AeHost* host, const AeWidget handle, const AeUiCellTextFn callback, void* user) {
    const auto ui = UiOf(host);
    if (!ui || !OnUiThread()) {
        return AE_ERR_DENIED;
    }
    Entry* const entry = Find(*ui, handle);
    if (As<prism::TableView>(entry) == nullptr) {
        return AE_ERR_NOT_FOUND;
    }
    entry->listeners->cellText = callback;
    entry->listeners->cellUser = user;
    entry->widget->invalidate();
    return AE_OK;
}

std::uint32_t TableSelection(const AeHost* host, const AeWidget handle, std::int32_t* rows, const std::uint32_t capacity) {
    const auto ui = UiOf(host);
    if (!ui || !OnUiThread()) {
        return 0U;
    }
    auto* const table = As<prism::TableView>(Find(*ui, handle));
    if (table == nullptr) {
        return 0U;
    }
    std::uint32_t written = 0U;
    for (const int row : table->selection()) {
        if (rows != nullptr && written < capacity) {
            rows[written] = row;
        }
        ++written;
    }
    return static_cast<std::uint32_t>(table->selection().size());
}

AeResult TableRefresh(const AeHost* host, const AeWidget handle) {
    const auto ui = UiOf(host);
    if (!ui || !OnUiThread()) {
        return AE_ERR_DENIED;
    }
    auto* const table = As<prism::TableView>(Find(*ui, handle));
    if (table == nullptr) {
        return AE_ERR_NOT_FOUND;
    }
    // The cells changed: take the rows over again (sorting reads the cells) and draw.
    table->setRowCount(table->rowCount());
    return AE_OK;
}

// ---------------------------------------------------------------- popups

} // namespace

std::vector<prism::MenuItem> ToMenu(const AeUiMenuItem* items, const std::uint32_t count, const Alive& alive) {
    std::vector<prism::MenuItem> out;
    for (std::uint32_t i = 0U; i < count; ++i) {
        const AeUiMenuItem& item = items[i];
        if (item.separator != 0) {
            out.push_back(prism::MenuItem::Sep());
            continue;
        }
        prism::MenuItem entry;
        entry.label = Safe(item.label);
        entry.shortcut = Safe(item.shortcut);
        entry.icon = IconNamed(Safe(item.icon));
        entry.enabled = item.enabled != 0;
        if (item.children != nullptr && item.childCount > 0U) {
            entry.sub = ToMenu(item.children, item.childCount, alive);
        } else if (item.invoke != nullptr) {
            entry.action = [alive, invoke = item.invoke, user = item.user] {
                if (alive->load()) {
                    invoke(user);
                }
            };
        }
        out.push_back(std::move(entry));
    }
    return out;
}

namespace {

bool PopupArgsValid(const AeUiMenuItem* items, const std::uint32_t count) {
    if (items == nullptr || count == 0U) {
        return false;
    }
    for (std::uint32_t i = 0U; i < count; ++i) {
        if (items[i].structSize < sizeof(AeUiMenuItem)) {
            return false;
        }
    }
    return true;
}

AeResult ShowMenu(const AeHost* host, const AeUiMenuItem* items, const std::uint32_t count, const float x, const float y) {
    const auto ui = UiOf(host);
    if (!ui || !OnUiThread()) {
        return AE_ERR_DENIED;
    }
    if (!PopupArgsValid(items, count)) {
        return AE_ERR_INVALID_ARGUMENT;
    }
    if (!prism::Application::exists()) {
        return AE_ERR_UNSUPPORTED;
    }
    prism::showContextMenu(ToMenu(items, count, ui->alive), {x, y});
    return AE_OK;
}

AeResult ShowSearchMenu(const AeHost* host, const AeUiMenuItem* items, const std::uint32_t count, const AeWidget anchor,
                        const char* placeholder) {
    const auto ui = UiOf(host);
    if (!ui || !OnUiThread()) {
        return AE_ERR_DENIED;
    }
    Entry* const entry = Find(*ui, anchor);
    if (entry == nullptr) {
        return AE_ERR_NOT_FOUND;
    }
    if (!PopupArgsValid(items, count)) {
        return AE_ERR_INVALID_ARGUMENT;
    }
    if (!prism::Application::exists()) {
        return AE_ERR_UNSUPPORTED;
    }
    prism::showSearchMenu(ToMenu(items, count, ui->alive), entry->widget->rect(), prism::PopupPlacement::Below,
                          placeholder != nullptr ? placeholder : "Search");
    return AE_OK;
}

AeResult ShowDialog(const AeHost* host, const char* title, const AeWidget content, const AeUiDialogButton* buttons,
                    const std::uint32_t buttonCount, const float width) {
    const auto ui = UiOf(host);
    if (!ui || !OnUiThread()) {
        return AE_ERR_DENIED;
    }
    Entry* const entry = Find(*ui, content);
    if (entry == nullptr) {
        return AE_ERR_NOT_FOUND;
    }
    if (buttons == nullptr || buttonCount == 0U) {
        return AE_ERR_INVALID_ARGUMENT;
    }
    if (!prism::Application::exists()) {
        return AE_ERR_UNSUPPORTED;
    }
    std::vector<prism::DialogButton> list;
    for (std::uint32_t i = 0U; i < buttonCount; ++i) {
        if (buttons[i].structSize < sizeof(AeUiDialogButton)) {
            return AE_ERR_INVALID_ARGUMENT;
        }
        prism::DialogButton button;
        button.label = Safe(buttons[i].label);
        button.primary = buttons[i].primary != 0;
        if (buttons[i].invoke != nullptr) {
            button.action = [alive = ui->alive, invoke = buttons[i].invoke, user = buttons[i].user] {
                if (alive->load()) {
                    invoke(user);
                }
            };
        }
        list.push_back(std::move(button));
    }
    prism::showDialog(Safe(title), entry->widget, std::move(list), width > 0.0F ? width : 440.0F);
    return AE_OK;
}

bool ValidTimelineRange(const double begin, const double end, const AeUiTimelineSpan* spans,
                        const std::uint32_t count) {
    return std::isfinite(begin) && std::isfinite(end) && std::isfinite(end - begin) && end >= begin &&
           count <= 8192U && (!count || spans);
}

AeResult ApplyTimelineTracks(TrackTimeline& timeline, const double begin, const double end,
                             std::vector<TrackTimeline::Track> tracks, const AeUiTimelineSpan* spans,
                             const std::uint32_t count) {
    std::vector<TrackTimeline::Span> blocks;
    blocks.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        const auto& span = spans[i];
        if (span.structSize < sizeof(AeUiTimelineSpan) || span.track >= tracks.size() ||
            !(span.startSeconds >= begin && span.endSeconds <= end && span.startSeconds <= span.endSeconds)) {
            return AE_ERR_INVALID_ARGUMENT;
        }
        blocks.push_back({span.track, span.startSeconds, span.endSeconds, Safe(span.label), span.accent});
    }
    timeline.Tracks(begin, end, std::move(tracks), std::move(blocks));
    return AE_OK;
}

AeResult TimelineSetTracks(const AeHost* host, const AeWidget handle, const double begin, const double end,
                           const char* const* names, const std::uint32_t tracks,
                           const AeUiTimelineSpan* spans, const std::uint32_t count) {
    const auto ui = UiOf(host);
    if (!ui || !OnUiThread()) return AE_ERR_DENIED;
    auto* timeline = As<TrackTimeline>(Find(*ui, handle));
    if (!timeline) return AE_ERR_NOT_FOUND;
    if (!ValidTimelineRange(begin, end, spans, count) || tracks > 16U || (tracks && !names)) return AE_ERR_INVALID_ARGUMENT;
    std::vector<TrackTimeline::Track> rows;
    rows.reserve(tracks);
    for (std::uint32_t i = 0; i < tracks; ++i) rows.push_back({{}, Safe(names[i]), -1, true, {}, 0U});
    return ApplyTimelineTracks(*timeline, begin, end, std::move(rows), spans, count);
}

AeResult TimelineSetHierarchy(const AeHost* host, const AeWidget handle, const double begin, const double end,
                              const AeUiTimelineTrack* tracks, const std::uint32_t trackCount,
                              const AeUiTimelineSpan* spans, const std::uint32_t count) {
    const auto ui = UiOf(host);
    if (!ui || !OnUiThread()) return AE_ERR_DENIED;
    auto* timeline = As<TrackTimeline>(Find(*ui, handle));
    if (!timeline) return AE_ERR_NOT_FOUND;
    if (!ValidTimelineRange(begin, end, spans, count) || trackCount > 128U || (trackCount && !tracks)) {
        return AE_ERR_INVALID_ARGUMENT;
    }
    std::vector<TrackTimeline::Track> rows;
    rows.reserve(trackCount);
    std::unordered_set<std::string> ids;
    for (std::uint32_t i = 0; i < trackCount; ++i) {
        const auto& track = tracks[i];
        if (track.structSize < sizeof(AeUiTimelineTrack) || !track.id || *track.id == '\0' ||
            track.parent < -1 || track.parent >= static_cast<int>(i) || !ids.emplace(track.id).second) {
            return AE_ERR_INVALID_ARGUMENT;
        }
        rows.push_back({track.id, Safe(track.label), track.parent, track.expandedByDefault != 0, {}, 0U});
    }
    return ApplyTimelineTracks(*timeline, begin, end, std::move(rows), spans, count);
}

const AeUiService kTable{
    {static_cast<std::uint32_t>(sizeof(AeUiService)), 3U},
    &Create,
    &Release,
    &Add,
    &Clear,
    &SetText,
    &GetText,
    &SetNumber,
    &GetNumber,
    &SetCallback,
    &AddDestroyHandler,
    &TableSetColumns,
    &TableSetCellText,
    &TableSelection,
    &TableRefresh,
    &ShowMenu,
    &ShowSearchMenu,
    &ShowDialog,
    &TimelineSetTracks,
    &TimelineSetHierarchy,
};

} // namespace

prism::Ref<prism::Widget> WidgetOfHandle(const AeWidget handle) {
    for (const auto& [context, ui] : Uis()) {
        if (const Entry* const entry = Find(*ui, handle)) {
            return entry->widget;
        }
    }
    return nullptr;
}

AeWidget AdoptWidget(const AeHost* host, prism::Ref<prism::Widget> widget, const AeWidgetKind kind) {
    const auto ui = UiOf(host);
    if (!ui || !widget) {
        return 0U;
    }
    Entry entry;
    entry.kind = kind;
    entry.widget = std::move(widget);
    entry.listeners = std::make_shared<Listeners>();
    entry.listeners->alive = ui->alive;
    entry.listeners->id = g_nextHandle++;
    const AeWidget handle = entry.listeners->id;
    ui->entries.emplace(handle, std::move(entry));
    return handle;
}

Alive PluginAlive(const AeHost* host) {
    const auto ui = UiOf(host);
    return ui ? ui->alive : nullptr;
}

const AeUiService* UiServiceTable() noexcept {
    return &kTable;
}

} // namespace AE::PluginServices
