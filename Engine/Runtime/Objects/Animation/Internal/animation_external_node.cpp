// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "animation_external_node.h"

#include <algorithm>
#include <charconv>
#include <cmath>

namespace AE::Scene {

bool AnimationExternalNodeRegistry::Register(std::shared_ptr<const IAnimationExternalNodeType> type) {
    if (type == nullptr || type->TypeName().empty()) {
        return false;
    }
    std::lock_guard lock(m_mutex);
    const bool added = m_types.emplace(std::string{type->TypeName()}, std::move(type)).second;
    if (added) m_revision.fetch_add(1U, std::memory_order_release);
    return added;
}

bool AnimationExternalNodeRegistry::Unregister(const std::string_view typeName) {
    std::lock_guard lock(m_mutex);
    const bool removed = m_types.erase(std::string{typeName}) > 0U;
    if (removed) m_revision.fetch_add(1U, std::memory_order_release);
    return removed;
}

std::shared_ptr<const IAnimationExternalNodeType> AnimationExternalNodeRegistry::Find(const std::string_view typeName) const {
    std::lock_guard lock(m_mutex);
    const auto found = m_types.find(std::string{typeName});
    return found == m_types.end() ? nullptr : found->second;
}

std::size_t AnimationExternalNodeRegistry::Count() const {
    std::lock_guard lock(m_mutex);
    return m_types.size();
}

std::vector<std::string> AnimationExternalNodeRegistry::Names() const {
    std::vector<std::string> names;
    {
        std::lock_guard lock(m_mutex);
        names.reserve(m_types.size());
        for (const auto& [name, type] : m_types) {
            names.push_back(name);
        }
    }
    std::ranges::sort(names);
    return names;
}

AnimationExternalNodeRegistry& AnimationExternalNodes() {
    static AnimationExternalNodeRegistry registry;
    return registry;
}

std::string ValidateAnimationExternalNode(const AnimationGraphNode& node) {
    if (node.kind != AnimationGraphNodeKind::External) {
        return {};
    }
    const std::shared_ptr<const IAnimationExternalNodeType> type = AnimationExternalNodes().Find(node.externalType);
    if (type && node.inputs.size() != ((type->IsPoseModifier() || type->IsRootWarp()) ? 1U : 0U)) return "Wrong number of plugin pose inputs.";
    return type == nullptr ? std::string{} : type->Validate(node);
}

namespace {

std::vector<std::string_view> Split(const std::string_view text, const char separator) {
    std::vector<std::string_view> parts;
    std::size_t start = 0U;
    while (true) {
        const std::size_t end = text.find(separator, start);
        if (end == std::string_view::npos) {
            parts.push_back(text.substr(start));
            return parts;
        }
        parts.push_back(text.substr(start, end - start));
        start = end + 1U;
    }
}

/// A plain decimal; the fallback when the text is empty or not a finite number.
float Decimal(const std::string_view text, const float fallback) {
    float value = 0.0F;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    return error == std::errc{} && end == text.data() + text.size() && std::isfinite(value) ? value : fallback;
}

} // namespace

std::vector<AnimationExternalField> ParseAnimationExternalFields(const std::string_view text) {
    constexpr std::size_t kFixedColumns = 9U;
    constexpr std::size_t kMaximumChoices = 256U;
    std::vector<AnimationExternalField> fields;
    std::size_t visible = 0U;
    std::size_t hidden = 0U;
    for (const std::string_view line : Split(text, '\n')) {
        if (visible == kMaximumAnimationExternalVisibleFields && hidden == kMaximumAnimationExternalHiddenFields) {
            break;
        }
        const std::vector<std::string_view> column = Split(line, '\t');
        if (column.size() < kFixedColumns || column[1].empty()) {
            continue;
        }
        AnimationExternalField field;
        if (column[0] == "number") {
            field.kind = AnimationExternalField::Kind::Number;
        } else if (column[0] == "bool") {
            field.kind = AnimationExternalField::Kind::Bool;
        } else if (column[0] == "bone") {
            field.kind = AnimationExternalField::Kind::Bone;
        } else if (column[0] == "text") {
            field.kind = AnimationExternalField::Kind::Text;
        } else if (column[0] == "hidden") {
            field.kind = AnimationExternalField::Kind::Hidden;
        } else if (column[0] == "choice") {
            field.kind = AnimationExternalField::Kind::Choice;
        } else {
            continue;
        }
        const bool isHidden = field.kind == AnimationExternalField::Kind::Hidden;
        auto& count = isHidden ? hidden : visible;
        const std::size_t limit = isHidden ? kMaximumAnimationExternalHiddenFields : kMaximumAnimationExternalVisibleFields;
        if (count == limit || std::ranges::any_of(fields, [&column](const AnimationExternalField& other) {
                return other.name == column[1];
            })) {
            continue;
        }
        field.name = std::string{column[1]};
        field.label = std::string{column[2]};
        field.tooltip = std::string{column[3]};
        field.minimum = Decimal(column[4], field.minimum);
        field.maximum = Decimal(column[5], field.maximum);
        if (field.minimum > field.maximum) {
            std::swap(field.minimum, field.maximum);
        }
        field.step = Decimal(column[6], field.step);
        if (!(field.step > 0.0F)) {
            field.step = 0.01F;
        }
        field.defaultNumber = std::clamp(Decimal(column[7], 0.0F), field.minimum, field.maximum);
        field.defaultText = std::string{column[8]};
        for (std::size_t i = kFixedColumns; i < column.size() && field.choices.size() < kMaximumChoices; ++i) {
            if (!column[i].empty()) {
                field.choices.emplace_back(column[i]);
            }
        }
        fields.push_back(std::move(field));
        ++count;
    }
    return fields;
}

std::string AnimationExternalDisplayName(const std::string_view typeName) {
    if (typeName == "posedrive.takedown_role") return "Legacy Interaction Role"; // Keep the serialized name.
    if (const auto registered = AnimationExternalNodes().Find(typeName);
        registered && !registered->Presentation().displayName.empty())
        return std::string{registered->Presentation().displayName};
    return AnimationExternalFallbackName(typeName);
}
std::string AnimationExternalFallbackName(const std::string_view typeName) {
    const std::size_t dot = typeName.rfind('.');
    std::string name{dot == std::string_view::npos ? typeName : typeName.substr(dot + 1U)};
    if (name.empty()) {
        return std::string{typeName};
    }
    bool wordStart = true;
    for (char& c : name) {
        if (c == '_') {
            c = ' ';
        }
        if (wordStart && c >= 'a' && c <= 'z') {
            c = static_cast<char>(c - 'a' + 'A');
        }
        wordStart = c == ' ';
    }
    return name;
}

std::vector<AnimationExternalField> DescribeAnimationExternalNode(const AnimationGraphNode& node) {
    if (node.kind != AnimationGraphNodeKind::External) {
        return {};
    }
    const std::shared_ptr<const IAnimationExternalNodeType> type = AnimationExternalNodes().Find(node.externalType);
    return type == nullptr ? std::vector<AnimationExternalField>{} : type->Fields(node);
}

namespace {

const AnimationExternalParameter* FindSetting(const AnimationGraphNode& node, const AnimationExternalField& field) {
    const auto found = std::ranges::find(node.externalParameters, field.name, &AnimationExternalParameter::name);
    return found == node.externalParameters.end() ? nullptr : &*found;
}

AnimationExternalValueKind StoredKind(const AnimationExternalField::Kind kind) {
    switch (kind) {
        case AnimationExternalField::Kind::Number: return AnimationExternalValueKind::Float;
        case AnimationExternalField::Kind::Bool: return AnimationExternalValueKind::Bool;
        case AnimationExternalField::Kind::Bone:
        case AnimationExternalField::Kind::Text:
        case AnimationExternalField::Kind::Choice:
        case AnimationExternalField::Kind::Hidden: break;
    }
    return AnimationExternalValueKind::Text;
}

} // namespace

float AnimationExternalNumber(const AnimationGraphNode& node, const AnimationExternalField& field) {
    const AnimationExternalParameter* setting = FindSetting(node, field);
    return setting != nullptr && setting->kind == StoredKind(field.kind) ? setting->value : field.defaultNumber;
}

std::string AnimationExternalText(const AnimationGraphNode& node, const AnimationExternalField& field) {
    const AnimationExternalParameter* setting = FindSetting(node, field);
    return setting != nullptr && setting->kind == AnimationExternalValueKind::Text ? setting->text : field.defaultText;
}

bool SetAnimationExternalSetting(AnimationGraphNode& node, const AnimationExternalField& field, const float number, const std::string& text) {
    if (node.kind != AnimationGraphNodeKind::External || field.name.empty()) {
        return false;
    }
    auto found = std::ranges::find(node.externalParameters, field.name, &AnimationExternalParameter::name);
    if (found == node.externalParameters.end()) {
        if (node.externalParameters.size() >= kMaximumAnimationExternalParameters) {
            return false;
        }
        node.externalParameters.push_back(AnimationExternalParameter{});
        found = node.externalParameters.end() - 1;
        found->name = field.name;
    }
    found->kind = StoredKind(field.kind);
    found->value = 0.0F;
    found->text.clear();
    if (found->kind == AnimationExternalValueKind::Text) {
        found->text = text;
    } else if (found->kind == AnimationExternalValueKind::Bool) {
        found->value = number >= 0.5F ? 1.0F : 0.0F;
    } else {
        found->value = std::clamp(number, field.minimum, field.maximum);
    }
    return true;
}

bool InitializeAnimationExternalNode(AnimationGraphNode& node, const std::string_view typeName) {
    const auto type = AnimationExternalNodes().Find(typeName);
    if (type == nullptr) {
        return false;
    }
    node.kind = AnimationGraphNodeKind::External;
    node.externalType = std::string{typeName};
    node.externalParameters.clear();
    node.externalSceneTarget = kInvalidEntity;
    node.inputs.assign(type->IsPoseModifier() || type->IsRootWarp() ? 1U : 0U, 0U);
    // Fields can depend on the settings set so far (for example, roles can depend on the selected interaction), so each is set in turn
    // and the description asked for again.
    for (std::size_t round = 0U; round < kMaximumAnimationExternalParameters; ++round) {
        const std::vector<AnimationExternalField> fields = DescribeAnimationExternalNode(node);
        bool added = false;
        for (const AnimationExternalField& field : fields) {
            if (field.kind != AnimationExternalField::Kind::Hidden && FindSetting(node, field) == nullptr) {
                added = SetAnimationExternalSetting(node, field, field.defaultNumber, field.defaultText) || added;
            }
        }
        if (!added) {
            break;
        }
    }
    return true;
}

std::string ExplainAnimationExternalNode(const AnimationGraphComponent& tree, const std::uint32_t nodeId) {
    for (std::size_t index = 0U; index < tree.nodes.size() && index < tree.nodeStates.size(); ++index) {
        if (tree.nodes[index].id != nodeId || tree.nodes[index].kind != AnimationGraphNodeKind::External) {
            continue;
        }
        const auto* instance = dynamic_cast<const IAnimationExternalNodeInstance*>(tree.nodeStates[index].external.Get());
        return instance == nullptr ? std::string{} : instance->Explain();
    }
    return {};
}

} // namespace AE::Scene
