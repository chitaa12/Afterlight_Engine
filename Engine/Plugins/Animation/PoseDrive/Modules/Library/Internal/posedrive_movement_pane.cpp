// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "posedrive_movement_pane.h"

#include "posedrive_environment.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <set>
#include <string_view>
#include <type_traits>
#include <utility>

namespace AE::PoseDrive {

namespace {

constexpr double kSpeedSliderMaximum = 12.0;

[[nodiscard]] std::string Trim(std::string_view text) {
    std::size_t begin = 0U;
    std::size_t end = text.size();
    while (begin < end && std::isspace(static_cast<unsigned char>(text[begin])) != 0) {
        ++begin;
    }
    while (end > begin && std::isspace(static_cast<unsigned char>(text[end - 1U])) != 0) {
        --end;
    }
    return std::string(text.substr(begin, end - begin));
}

[[nodiscard]] std::string Num(const double value, const char* format = "%g") {
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), format, value);
    return buffer;
}

[[nodiscard]] bool ParseNumber(std::string_view text, double& out) {
    const std::string trimmed = Trim(text);
    if (trimmed.empty()) {
        return false;
    }
    char* end = nullptr;
    const double value = std::strtod(trimmed.c_str(), &end);
    if (end != trimmed.c_str() + trimmed.size() || !std::isfinite(value)) {
        return false;
    }
    out = value;
    return true;
}

[[nodiscard]] ae::Widget Dim(const std::string& text, const std::string& font = "small") {
    ae::Widget label = ae::Label(text);
    label.Font(font).Color("dim");
    return label;
}

[[nodiscard]] ae::Widget Heading(const std::string& text) {
    ae::Widget label = ae::Label(text);
    label.Font("semibold");
    return label;
}

[[nodiscard]] ae::Slot Centre() {
    return ae::Slot::Aligned(AE_ALIGN_START, AE_ALIGN_CENTER);
}

template <class F>
[[nodiscard]] auto Guard(const std::weak_ptr<MovementPane>& weak, F fn) {
    return [weak, fn = std::move(fn)](auto&&... args) {
        using Result = std::invoke_result_t<const F&, MovementPane&, decltype(args)&...>;
        if (const std::shared_ptr<MovementPane> self = weak.lock()) {
            return fn(*self, args...);
        }
        if constexpr (!std::is_void_v<Result>) {
            return Result{};
        }
    };
}

/// A slider's sensible range for an environment number, for the test panel.
struct EnvironmentRange final {
    double low;
    double high;
};
[[nodiscard]] EnvironmentRange RangeOf(const std::string& name) {
    if (name == "env.slope") {
        return {0.0, 90.0};
    }
    if (name == "env.groundHeight") {
        return {-2.0, 2.0};
    }
    if (name == "env.dropAhead") {
        return {-1.0, 5.0};
    }
    return {0.0, 5.0};
}

} // namespace

MovementPane::MovementPane(PoseDatabaseDocument& document, std::function<void()> changed)
    : m_document(document), m_changed(std::move(changed)) {}

// ------------------------------------------------------------------------------------------------ document

std::vector<MovementCategory> MovementPane::Parsed() const {
    std::vector<MovementCategory> out;
    for (const CategoryRule& rule : m_document.Categories()) {
        MovementParseResult parsed = ParseMovementCategory(rule.id, rule.text);
        if (parsed.problem.empty()) {
            out.push_back(std::move(parsed.category));
        }
    }
    return out;
}

void MovementPane::Commit(const std::vector<MovementCategory>& categories) {
    std::vector<CategoryRule> rules;
    for (const MovementCategory& category : categories) {
        rules.push_back(CategoryRule{category.id, FormatMovementCategory(category)});
    }
    if (m_document.SetCategories(std::move(rules))) {
        if (m_changed) {
            m_changed();
        }
    }
    m_signature.clear();   // the cards show the document again
}

void MovementPane::Apply(const std::function<void(std::vector<MovementCategory>&)>& edit) {
    std::vector<MovementCategory> categories = Parsed();
    edit(categories);
    Commit(categories);
}

std::string MovementPane::Signature() const {
    std::string key;
    for (const CategoryRule& rule : m_document.Categories()) {
        key += rule.id + "=" + rule.text + ";";
    }
    key += "|";
    for (const std::string& tag : m_document.Schema().tags) {
        key += tag + ",";
    }
    return key;
}

// ------------------------------------------------------------------------------------------------ widgets

ae::Widget MovementPane::Build() {
    const std::weak_ptr<MovementPane> weak = weak_from_this();
    ae::Widget left = ae::VBox(4.0);
    left.Padding(8.0);
    ae::Widget header = ae::HBox(6.0);
    header.Add(Heading("Movement categories"), ae::Slot::Aligned(AE_ALIGN_FILL, AE_ALIGN_CENTER).Stretch(1.0F));
    ae::Widget add = ae::ToolButton("plus", "Add a category", "Category");
    add.OnClick(Guard(weak, [](MovementPane& self) { self.AddCategory(); }));
    header.Add(add, Centre());
    left.Add(header);
    m_summary = Dim("");
    left.Add(m_summary);
    m_cards = ae::VBox(6.0);
    left.Add(ae::Scroll().Add(m_cards), ae::Slot::Fill());

    ae::Widget right = ae::VBox(6.0);
    right.Padding(8.0);
    right.Add(Heading("Try it"));
    right.Add(Dim("Move the sliders as if the game said it. No character moves."));
    m_testBox = ae::VBox(6.0);
    right.Add(m_testBox);
    m_testResult = ae::Label("");
    m_testResult.Font("semibold");
    right.Add(m_testResult);
    m_testClips = Dim("");
    right.Add(m_testClips);
    auto test = ae::Panel().Add(ae::Scroll().Add(right));
#ifdef __ANDROID__
    auto pages = ae::Stack();
    pages.Add(left);
    pages.Add(test);
    auto tabs = ae::Segmented({"Rules", "Test rules"}, 0);
    tabs.OnChanged([pages](const ae::Event& e) mutable { pages.Selected(e.row); });
    auto body = ae::VBox(4);
    body.Add(tabs);
    body.Add(pages, ae::Slot::Fill());
    return body;
#else
    auto split = ae::SplitH();
    split.Add(left, ae::Slot::Pane(0.0F, 360.0F).Stretch(1.0F));
    split.Add(test, ae::Slot::Pane(340.0F, 260.0F));
    return split;
#endif
}

void MovementPane::Refresh() {
    const std::string signature = Signature();
    if (signature != m_signature) {
        m_signature = signature;
        RebuildCards();
        RebuildTest();
    }
    if (m_testStale) {
        UpdateTest();
    }
}

void MovementPane::RebuildCards() {
    m_cards.Clear();
    m_badges.clear();
    m_warnings.clear();
    const std::vector<MovementCategory> categories = Parsed();
    if (m_document.Categories().empty()) {
        m_cards.Add(Dim("No category yet. A category says when a kind of movement applies (a speed, a direction, something about the "
                        "environment) and which tagged poses it searches. Add one to start.", "regular"));
    }
    for (std::size_t i = 0U; i < categories.size(); ++i) {
        m_cards.Add(BuildCard(i, categories[i]));
    }
    std::string summary = std::to_string(categories.size()) + (categories.size() == 1U ? " category" : " categories");
    const auto ambiguous = AmbiguousMovementCategories(categories);
    if (!ambiguous.empty()) {
        summary += ". Same size and overlapping, so the first one wins there: ";
        for (std::size_t i = 0U; i < ambiguous.size(); ++i) {
            summary += (i == 0U ? "" : ", ") + categories[ambiguous[i].first].id + " / " + categories[ambiguous[i].second].id;
        }
    }
    m_summary.Text(summary).Color(ambiguous.empty() ? "dim" : "warning");
    m_testStale = true;
}

ae::Widget MovementPane::BuildCard(const std::size_t index, const MovementCategory& category) {
    const std::weak_ptr<MovementPane> weak = weak_from_this();
    const std::string id = category.id;
    ae::Widget card = ae::Panel();
    ae::Widget column = ae::VBox(4.0);
    column.Padding(8.0);

    ae::Widget header = ae::HBox(6.0);
    header.Add(Heading(id), Centre());
    ae::Widget badge = Dim("");
    badge.Color("success");
    m_badges.push_back(badge);
    header.Add(badge, Centre());
    ae::Widget warning = Dim("");
    warning.Color("error");
    m_warnings.push_back(warning);
    header.Add(warning, ae::Slot::Aligned(AE_ALIGN_FILL, AE_ALIGN_CENTER).Stretch(1.0F));
    ae::Widget rename = ae::ToolButton("settings", "Rename the category");
    rename.OnClick(Guard(weak, [index, id](MovementPane& self) {
        self.AskName("Rename category", "Name", id, [weak = self.weak_from_this(), index](const std::string& name) {
            if (const auto pane = weak.lock()) {
                pane->Apply([&](std::vector<MovementCategory>& all) {
                    if (index < all.size()) {
                        all[index].id = name;
                    }
                });
            }
        });
    }));
    header.Add(rename, Centre());
    ae::Widget duplicate = ae::ToolButton("duplicate", "Duplicate the category");
    duplicate.OnClick(Guard(weak, [index](MovementPane& self) {
        self.Apply([&](std::vector<MovementCategory>& all) {
            if (index >= all.size()) {
                return;
            }
            MovementCategory copy = all[index];
            std::string name = copy.id + "_2";
            for (std::size_t n = 3U; std::ranges::any_of(all, [&](const MovementCategory& c) { return c.id == name; }); ++n) {
                name = copy.id + "_" + std::to_string(n);
            }
            copy.id = name;
            all.insert(all.begin() + static_cast<std::ptrdiff_t>(index) + 1, std::move(copy));
        });
    }));
    header.Add(duplicate, Centre());
    ae::Widget remove = ae::ToolButton("trash", "Remove the category");
    remove.OnClick(Guard(weak, [index](MovementPane& self) {
        self.Apply([&](std::vector<MovementCategory>& all) {
            if (index < all.size()) {
                all.erase(all.begin() + static_cast<std::ptrdiff_t>(index));
            }
        });
    }));
    header.Add(remove, Centre());
    column.Add(header);

    // A range: a switch to use it, and two sliders with their numbers.
    const auto rangeRow = [&](const std::string& title, const bool on, const double low, const double high, const double sliderLow,
                              const double sliderHigh, const std::string& unit,
                              std::function<void(MovementCategory&, bool, double, double)> set) {
        ae::Widget row = ae::HBox(6.0);
        ae::Widget use = ae::CheckBox(title, on);
        use.FixedWidth(92.0);
        ae::Widget from = ae::Slider(sliderLow, sliderHigh, std::clamp(low, sliderLow, sliderHigh));
        ae::Widget to = ae::Slider(sliderLow, sliderHigh, std::clamp(high, sliderLow, sliderHigh));
        ae::Widget text = Dim(Num(low) + " .. " + Num(high) + " " + unit);
        text.FixedWidth(110.0);
        from.Enabled(on);
        to.Enabled(on);
        const auto values = [from, to] { return std::pair{std::round(from.Get(AE_NUM_VALUE) * 20.0) / 20.0, std::round(to.Get(AE_NUM_VALUE) * 20.0) / 20.0}; };
        const auto write = [weak, index, set, values, use](const bool usedNow) {
            return Guard(weak, [index, set, values, usedNow, use](MovementPane& self) {
                auto [a, b] = values();
                if (a > b) {
                    std::swap(a, b);
                }
                self.Apply([&](std::vector<MovementCategory>& all) {
                    if (index < all.size()) {
                        set(all[index], use.IsChecked() && usedNow, a, b);
                    }
                });
            });
        };
        use.On(AE_EVENT_CHANGED, [write](const ae::Event&) { write(true)(); });
        ae::Widget label = text;
        from.On(AE_EVENT_CHANGED, [values, label, unit](const ae::Event&) mutable {
            const auto [a, b] = values();
            label.Text(Num(std::min(a, b)) + " .. " + Num(std::max(a, b)) + " " + unit);
        });
        to.On(AE_EVENT_CHANGED, [values, label, unit](const ae::Event&) mutable {
            const auto [a, b] = values();
            label.Text(Num(std::min(a, b)) + " .. " + Num(std::max(a, b)) + " " + unit);
        });
        from.On(AE_EVENT_COMMIT, [write](const ae::Event&) { write(true)(); });
        to.On(AE_EVENT_COMMIT, [write](const ae::Event&) { write(true)(); });
#ifdef __ANDROID__
        auto block = ae::VBox(2);
        auto caption = ae::HBox(6);
        caption.Add(use, Centre());
        caption.Add(text, Centre());
        block.Add(caption);
#else
        row.Add(use, Centre());
#endif
        row.Add(from, ae::Slot::Aligned(AE_ALIGN_FILL, AE_ALIGN_CENTER).Stretch(1.0F));
        row.Add(to, ae::Slot::Aligned(AE_ALIGN_FILL, AE_ALIGN_CENTER).Stretch(1.0F));
#ifdef __ANDROID__
        block.Add(row);
        return block;
#else
        row.Add(text, Centre());
        return row;
#endif
    };
    column.Add(rangeRow("Speed", category.hasSpeed, category.speedMin, category.speedMax, 0.0, kSpeedSliderMaximum, "m/s",
                        [](MovementCategory& c, const bool use, const double a, const double b) {
                            c.hasSpeed = use;
                            c.speedMin = static_cast<float>(a);
                            c.speedMax = static_cast<float>(b);
                        }));
    column.Add(rangeRow("Direction", category.hasDirection, category.directionMin, category.directionMax, -180.0, 180.0, "deg",
                        [](MovementCategory& c, const bool use, const double a, const double b) {
                            c.hasDirection = use;
                            c.directionMin = static_cast<float>(a);
                            c.directionMax = static_cast<float>(b);
                        }));

    // Conditions on the environment or a graph number.
    for (std::size_t c = 0U; c < category.conditions.size(); ++c) {
        const MovementCondition& condition = category.conditions[c];
        ae::Widget row = ae::HBox(6.0);
        ae::Widget name = ae::Label(condition.parameter);
#ifdef __ANDROID__
        name.FixedWidth(90.0);
#else
        name.FixedWidth(130.0);
#endif
        row.Add(name, Centre());
        ae::Widget low = ae::TextInput(Num(condition.min), "from");
        ae::Widget high = ae::TextInput(Num(condition.max), "to");
        low.FixedWidth(70.0);
        high.FixedWidth(70.0);
        const auto commit = Guard(weak, [index, c, low, high](MovementPane& self) {
            double a = 0.0;
            double b = 0.0;
            if (!ParseNumber(low.GetText(), a) || !ParseNumber(high.GetText(), b) || a > b) {
                self.m_signature.clear();   // a bad number: show what the document has
                return;
            }
            self.Apply([&](std::vector<MovementCategory>& all) {
                if (index < all.size() && c < all[index].conditions.size()) {
                    all[index].conditions[c].min = a;
                    all[index].conditions[c].max = b;
                }
            });
        });
        low.On(AE_EVENT_COMMIT, [commit](const ae::Event&) { commit(); });
        high.On(AE_EVENT_COMMIT, [commit](const ae::Event&) { commit(); });
        row.Add(low, Centre());
        row.Add(Dim(".."), Centre());
        row.Add(high, Centre());
        ae::Widget drop = ae::ToolButton("close", "Remove the condition");
        drop.OnClick(Guard(weak, [index, c](MovementPane& self) {
            self.Apply([&](std::vector<MovementCategory>& all) {
                if (index < all.size() && c < all[index].conditions.size()) {
                    all[index].conditions.erase(all[index].conditions.begin() + static_cast<std::ptrdiff_t>(c));
                }
            });
        }));
        row.Add(drop, Centre());
        column.Add(row);
    }
    ae::Widget condition = ae::Button("+ Condition", "plus");
    condition.Tooltip("Only apply the category while something about the environment or the graph holds");
    condition.OnClick([weak, index, condition] {
        // The menu opens under the button: the editor has no position for a button, so it opens at the card.
        if (const auto self = weak.lock()) {
            self->AddCondition(index, 0.0F, 0.0F);
        }
    });
    column.Add(condition, Centre());

    // The tags the category searches.
    ae::Widget tags = ae::HBox(8.0);
#ifdef __ANDROID__
    column.Add(Dim("Search tags"));
    unsigned tagColumn = 0;
#else
    tags.Add(Dim("Searches poses tagged"), Centre());
#endif
    if (m_document.Schema().tags.empty()) {
        tags.Add(Dim("(the schema has no tags: add some in Database Details)"), Centre());
    }
    for (const std::string& tag : m_document.Schema().tags) {
        const bool on = std::ranges::find(category.tags, tag) != category.tags.end();
        ae::Widget box = ae::CheckBox(tag, on);
        box.On(AE_EVENT_CHANGED, [weak, index, tag](const ae::Event& event) {
            if (const auto self = weak.lock()) {
                const bool checked = event.value > 0.5F;
                self->Apply([&](std::vector<MovementCategory>& all) {
                    if (index >= all.size()) {
                        return;
                    }
                    auto& list = all[index].tags;
                    std::erase(list, tag);
                    if (checked) {
                        list.push_back(tag);
                    }
                });
            }
        });
#ifdef __ANDROID__
        box.MinHeight(34);
        tags.Add(box, ae::Slot::Aligned(AE_ALIGN_FILL, AE_ALIGN_CENTER).Stretch(1));
        if (++tagColumn == 2) {
            column.Add(tags);
            tags = ae::HBox(8.0);
            tagColumn = 0;
        }
#else
        tags.Add(box, Centre());
#endif
    }
    column.Add(tags);
    card.Add(column);
    return card;
}

void MovementPane::AddCategory() {
    Apply([&](std::vector<MovementCategory>& all) {
        MovementCategory category;
        std::size_t n = all.size() + 1U;
        category.id = "category" + std::to_string(n);
        while (std::ranges::any_of(all, [&](const MovementCategory& c) { return c.id == category.id; })) {
            category.id = "category" + std::to_string(++n);
        }
        category.hasSpeed = true;
        category.speedMin = 0.0F;
        category.speedMax = 1.0F;
        const auto& tags = m_document.Schema().tags;
        if (!tags.empty()) {
            category.tags.push_back(tags.front());
        }
        all.push_back(std::move(category));
    });
}

void MovementPane::AddCondition(const std::size_t index, const float x, const float y) {
    const std::weak_ptr<MovementPane> weak = weak_from_this();
    std::vector<MovementCategory> all = Parsed();
    if (index >= all.size()) {
        return;
    }
    std::vector<ae::MenuItem> items;
    const auto add = [weak, index](const std::string& name, const double low, const double high) {
        return [weak, index, name, low, high] {
            if (const auto self = weak.lock()) {
                self->Apply([&](std::vector<MovementCategory>& list) {
                    if (index >= list.size() ||
                        std::ranges::any_of(list[index].conditions, [&](const MovementCondition& c) { return c.parameter == name; })) {
                        return;
                    }
                    list[index].conditions.push_back(MovementCondition{name, low, high});
                });
            }
        };
    };
    for (const std::string_view name : EnvironmentNames()) {
        const EnvironmentRange range = RangeOf(std::string(name));
        const bool used = std::ranges::any_of(all[index].conditions, [&](const MovementCondition& c) { return c.parameter == name; });
        ae::MenuItem item = ae::MenuItem::Item(std::string(name), add(std::string(name), range.low, range.low + (range.high - range.low) * 0.2), "", "search");
        item.enabled = !used;
        items.push_back(std::move(item));
    }
    items.push_back(ae::MenuItem::Sep());
    items.push_back(ae::MenuItem::Item("A number of the graph...", [weak, index, add] {
        if (const auto self = weak.lock()) {
            self->AskName("Graph number", "Name", {}, [add](const std::string& name) { add(name, 0.0, 1.0)(); });
        }
    }));
    ae::ShowMenu(items, x, y);
}

void MovementPane::AskName(const std::string& title, const std::string& label, const std::string& initial,
                           std::function<void(const std::string&)> accepted) {
    ae::Widget field = ae::TextInput(initial, label);
    ae::Widget form = ae::VBox(6.0);
    form.Padding(8.0);
    form.Add(field);
    ae::ShowDialog(title, form,
                   {{"Cancel", false, {}}, {"OK", true, [field, accepted = std::move(accepted)] { accepted(Trim(field.GetText())); }}}, 360.0F);
}

// ------------------------------------------------------------------------------------------------ the test panel

void MovementPane::RebuildTest() {
    const std::weak_ptr<MovementPane> weak = weak_from_this();
    m_testBox.Clear();
    const std::vector<MovementCategory> categories = Parsed();
    const auto slider = [&](const std::string& title, const double low, const double high, const double value, const std::string& unit,
                            std::function<void(MovementPane&, double)> set) {
        ae::Widget row = ae::VBox(2.0);
        ae::Widget text = Dim(title + ": " + Num(value, "%.2f") + " " + unit, "regular");
        ae::Widget bar = ae::Slider(low, high, std::clamp(value, low, high));
        bar.On(AE_EVENT_CHANGED, [weak, set, text, title, unit](const ae::Event& event) mutable {
            if (const auto self = weak.lock()) {
                set(*self, event.value);
                self->m_testStale = true;
                text.Text(title + ": " + Num(event.value, "%.2f") + " " + unit);
            }
        });
        row.Add(text);
        row.Add(bar);
        return row;
    };
    bool velocity = false;
    std::set<std::string> numbers;
    for (const MovementCategory& category : categories) {
        velocity = velocity || category.hasSpeed || category.hasDirection;
        for (const MovementCondition& condition : category.conditions) {
            numbers.insert(condition.parameter);
        }
    }
    // Clips refused by their requirements read numbers too.
    for (const DocumentClip& clip : m_document.Clips()) {
        for (const std::string& requirement : clip.requirements) {
            const MovementConditionResult parsed = ParseRequirement(requirement);
            if (parsed.problem.empty()) {
                numbers.insert(parsed.condition.parameter);
            }
        }
    }
    if (velocity) {
        m_testBox.Add(slider("Speed", 0.0, kSpeedSliderMaximum, m_testSpeed, "m/s", [](MovementPane& self, const double v) { self.m_testSpeed = static_cast<float>(v); }));
        m_testBox.Add(slider("Direction", -180.0, 180.0, m_testDirection, "deg", [](MovementPane& self, const double v) { self.m_testDirection = static_cast<float>(v); }));
    }
    for (const std::string& name : numbers) {
        const EnvironmentRange range = IsEnvironmentName(name) ? RangeOf(name) : EnvironmentRange{0.0, 1.0};
        const auto found = m_testNumbers.find(name);
        m_testBox.Add(slider(name, range.low, range.high, found == m_testNumbers.end() ? range.low : found->second, "",
                             [name](MovementPane& self, const double v) { self.m_testNumbers[name] = v; }));
    }
    if (!velocity && numbers.empty()) {
        m_testBox.Add(Dim("Add a category with a speed, a direction or a condition to try it."));
    }
    m_testStale = true;
}

void MovementPane::UpdateTest() {
    m_testStale = false;
    const std::vector<MovementCategory> categories = Parsed();
    MovementSelector selector;
    for (const MovementCategory& category : categories) {
        std::string ignored;
        static_cast<void>(selector.Add(category, ignored));
    }
    MovementState state;
    state.hasVelocity = true;
    state.speed = m_testSpeed;
    state.directionDegrees = m_testDirection;
    state.number = [this](const std::string& name, double& out) {
        const auto found = m_testNumbers.find(name);
        if (found == m_testNumbers.end()) {
            return false;
        }
        out = found->second;
        return true;
    };
    const int winner = categories.empty() ? -1 : selector.Select(state, -1, MovementMargins{});
    for (std::size_t i = 0U; i < m_badges.size() && i < categories.size(); ++i) {
        m_badges[i].Text(static_cast<int>(i) == winner ? "wins now" : "");
        const std::string problem = m_document.CategoryProblem(categories[i].id);
        m_warnings[i].Text(problem);
    }
    m_testResult.Text(winner >= 0 ? "Wins: " + categories[static_cast<std::size_t>(winner)].id
                                  : (categories.empty() ? std::string{} : "No category fits."))
        .Color(winner >= 0 ? "success" : "error");
    // How many clips the made-up environment refuses.
    std::size_t refused = 0U;
    std::size_t withRequirements = 0U;
    for (const DocumentClip& clip : m_document.Clips()) {
        if (!clip.enabled || clip.requirements.empty()) {
            continue;
        }
        ++withRequirements;
        for (const std::string& requirement : clip.requirements) {
            const MovementConditionResult parsed = ParseRequirement(requirement);
            double value = 0.0;
            if (!parsed.problem.empty() || !state.number(parsed.condition.parameter, value) || value < parsed.condition.min ||
                value > parsed.condition.max) {
                ++refused;
                break;
            }
        }
    }
    m_testClips.Text(withRequirements == 0U ? "No clip has a requirement."
                                            : std::to_string(refused) + " of " + std::to_string(withRequirements) +
                                                  " clips with a requirement are refused here.");
}

} // namespace AE::PoseDrive
