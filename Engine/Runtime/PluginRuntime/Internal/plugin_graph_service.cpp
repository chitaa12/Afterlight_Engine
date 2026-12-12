// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "plugin_runtime_internal.h"

#include "animation_external_node.h"
#include "animation_graph_component.h"
#include "plugin_host_context.h"
#include "skeleton_3d.h"
#include "time_pose_contract.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <atomic>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <unordered_set>

/// What a plugin sees of a node and of a step: windows onto the engine's own records, valid for one call.
struct AeGraphNodeView {
    const AE::Scene::AnimationGraphNode* node = nullptr;
};

struct AeGraphStepContext {
    const std::vector<AE::Scene::AnimationParameter>* parameters = nullptr;
};

namespace AE::PluginRuntime {

namespace {

std::uint32_t CopyOut(const std::string& text, char* buffer, const std::uint32_t capacity) {
    const std::uint32_t needed = static_cast<std::uint32_t>(text.size() + 1U);
    if (buffer != nullptr && capacity > 0U) {
        const std::uint32_t count = std::min<std::uint32_t>(capacity - 1U, static_cast<std::uint32_t>(text.size()));
        std::memcpy(buffer, text.data(), count);
        buffer[count] = '\0';
    }
    return needed;
}

std::string TextOut(std::uint32_t (*copy)(void*, char*, std::uint32_t), void* user) {
    std::string text(256U, '\0');
    std::uint32_t needed = copy(user, text.data(), static_cast<std::uint32_t>(text.size()));
    if (needed == 0U) {
        return {};
    }
    if (needed > text.size()) {
        text.assign(needed, '\0');
        copy(user, text.data(), static_cast<std::uint32_t>(text.size()));
    }
    text.resize(std::strlen(text.c_str()));
    return text;
}

/// What a registered type shares with its instances. The instances may outlive the plugin's library only as empty shells:
/// when the plugin unloads, `Retire` destroys what is alive through the plugin and the shells do nothing after.
struct Binding final {
    AeGraphNodeType type{};
    std::string name;
    std::mutex mutex;
    mutable std::shared_mutex calls;
    std::unordered_set<void*> live;
    std::atomic<bool> alive{true};

    void* Adopt(void* instance) {
        if (instance != nullptr) {
            std::scoped_lock lock(mutex);
            live.insert(instance);
        }
        return instance;
    }
    /// Destroys `instance` through the plugin if it is still the plugin's to destroy.
    void Release(void* instance) {
        std::unique_lock call(calls);
        if (instance == nullptr) {
            return;
        }
        {
            std::scoped_lock lock(mutex);
            if (!alive.load() || live.erase(instance) == 0U) {
                return;
            }
        }
        type.destroy(type.user, instance);
    }
    void Retire() {
        std::unique_lock call(calls);
        std::unordered_set<void*> rest;
        {
            std::scoped_lock lock(mutex);
            alive.store(false);
            rest.swap(live);
        }
        for (void* instance : rest) {
            type.destroy(type.user, instance);
        }
    }
};

class Instance final : public Scene::IAnimationExternalNodeInstance {
public:
    Instance(std::shared_ptr<Binding> binding, void* handle) : m_binding(std::move(binding)), m_handle(handle) {}
    ~Instance() override {
        m_binding->Release(m_handle);
    }
    Instance(const Instance&) = delete;
    Instance& operator=(const Instance&) = delete;

    [[nodiscard]] std::unique_ptr<Scene::IAnimationExternalInstance> Clone() const override {
        std::scoped_lock instanceGuard(m_instanceMutex);
        std::shared_lock callGuard(m_binding->calls);
        if (!m_binding->alive.load()) {
            return nullptr;
        }
        void* const copy = m_binding->Adopt(m_binding->type.clone(m_binding->type.user, m_handle));
        return copy != nullptr ? std::make_unique<Instance>(m_binding, copy) : nullptr;
    }

    [[nodiscard]] std::optional<Scene::AnimationExternalPlayback> Step(const Scene::AnimationExternalContext& context) override {
        std::scoped_lock instanceGuard(m_instanceMutex);
        std::shared_lock callGuard(m_binding->calls);
        if (!m_binding->alive.load()) {
            return std::nullopt;
        }
        AeGraphStepContext view{&context.parameters};
        AeGraphStep step{};
        step.structSize = sizeof(step);
        step.deltaSeconds = context.deltaSeconds;
        step.playingClip = context.playingClip.value;
        step.playingTimeSeconds = context.playingTimeSeconds;
        step.playing = context.playing ? 1 : 0;
        step.graphNodeId = context.node.id;
        if (context.liveOwner != Scene::kInvalidEntity) {
            step.ownerIndex = context.liveOwner.index;
            step.ownerGeneration = context.liveOwner.generation;
            step.isLive = 1;
        }
        AeGraphPlayback out{};
        out.structSize = sizeof(out);
        if (m_binding->type.step(m_binding->type.user, m_handle, &view, &step, &out) == 0) {
            return std::nullopt;
        }
        Scene::AnimationExternalPlayback playback;
        playback.clip = Asset::AssetGuid{out.clip};
        playback.timeSeconds = out.timeSeconds;
        playback.speed = out.speed;
        playback.loop = out.loop != 0;
        playback.fadeSeconds = out.fadeSeconds;
        return playback;
    }

    [[nodiscard]] bool IsPoseModifier() const noexcept override { return m_binding->type.modifyPose != nullptr; }
    void ModifyPose(const Scene::AnimationExternalContext &context, std::span<const Scene::SkeletonBone> bones,
                    std::span<Core::TransformPose> pose) override {
        std::scoped_lock instanceGuard(m_instanceMutex);
        std::shared_lock callGuard(m_binding->calls);
        if (!m_binding->alive.load() || !IsPoseModifier() || bones.size() != pose.size() ||
            pose.size() > Scene::kMaximumSkeletonBones)
            return;
        std::array<AeGraphPoseBone, Scene::kMaximumSkeletonBones> names{};
        std::array<AeBoneTransform, Scene::kMaximumSkeletonBones> local{};
        for (std::size_t i = 0; i < pose.size(); ++i) {
            names[i] = {bones[i].name.c_str(), bones[i].parentIndex};
            const auto &p = pose[i];
            local[i] = {{p.position.x, p.position.y, p.position.z},
                        {p.rotation.x, p.rotation.y, p.rotation.z, p.rotation.w},
                        {p.scale.x, p.scale.y, p.scale.z}};
        }
        AeGraphPose view{sizeof(AeGraphPose), static_cast<uint32_t>(pose.size()), names.data(), local.data()};
        const AeGraphStepContext step{&context.parameters};
        if (m_binding->type.modifyPose(m_binding->type.user, m_handle, &step, context.deltaSeconds, &view) != AE_OK)
            return;
        // Validate the entire output before committing any bone. Plugins cannot stretch the skeleton.
        for (std::size_t i = 0; i < pose.size(); ++i) {
            float length = 0.0F;
            for (float q : local[i].rotation) {
                if (!std::isfinite(q))
                    return;
                length += q * q;
            }
            if (!std::isfinite(length) || length < 1.0e-8F)
                return;
        }
        for (std::size_t i = 0; i < pose.size(); ++i) {
            const auto &q = local[i].rotation;
            const auto &original = pose[i].rotation;
            if (q[0] == original.x && q[1] == original.y && q[2] == original.z && q[3] == original.w)
                continue;
            const float inverse = 1.0F / std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
            pose[i].rotation = Math::Quaternion{q[0] * inverse, q[1] * inverse, q[2] * inverse, q[3] * inverse};
        }
    }
    [[nodiscard]] std::string Explain() const override {
        std::scoped_lock instanceGuard(m_instanceMutex);
        std::shared_lock callGuard(m_binding->calls);
        if (!m_binding->alive.load() || m_binding->type.explain == nullptr) {
            return {};
        }
        struct Call {
            const Binding *binding;
            void *handle;
        } call{m_binding.get(), m_handle};
        return TextOut(
            [](void* raw, char* buffer, const std::uint32_t capacity) {
                const auto* c = static_cast<Call*>(raw);
                return c->binding->type.explain(c->binding->type.user, c->handle, buffer, capacity);
            },
            &call);
    }

private:
    std::shared_ptr<Binding> m_binding;
    void* m_handle;
    mutable std::mutex m_instanceMutex;
};

/// How much of `AeGraphNodeType` a plugin built before `describe` filled in.
constexpr std::uint32_t DescribeEnd() {
    return static_cast<std::uint32_t>(offsetof(AeGraphNodeType, describe) + sizeof(AeGraphNodeType::describe));
}
constexpr std::uint32_t kRequiredTypeSize = static_cast<std::uint32_t>(offsetof(AeGraphNodeType, describe));

class NodeType final : public Scene::IAnimationExternalNodeType {
public:
    explicit NodeType(std::shared_ptr<Binding> binding) : m_binding(std::move(binding)) {}

    [[nodiscard]] bool IsPoseModifier() const noexcept override { return m_binding->type.modifyPose != nullptr; }
    [[nodiscard]] std::string_view TypeName() const noexcept override {
        return m_binding->name;
    }
    [[nodiscard]] bool OfferedInPalette() const noexcept override {
        return (m_binding->type.flags & AE_GRAPH_NODE_HIDE_FROM_PALETTE) == 0U;
    }
    [[nodiscard]] std::string Validate(const Scene::AnimationGraphNode& node) const override {
        std::shared_lock callGuard(m_binding->calls);
        if (!m_binding->alive.load()) {
            return {};
        }
        struct Call {
            const Binding* binding;
            AeGraphNodeView view;
        } call{m_binding.get(), AeGraphNodeView{&node}};
        return TextOut(
            [](void* raw, char* buffer, const std::uint32_t capacity) {
                const auto* c = static_cast<Call*>(raw);
                return c->binding->type.validate(c->binding->type.user, &c->view, buffer, capacity);
            },
            &call);
    }
    [[nodiscard]] std::vector<Scene::AnimationExternalField> Fields(const Scene::AnimationGraphNode& node) const override {
        std::shared_lock callGuard(m_binding->calls);
        if (!m_binding->alive.load() || m_binding->type.structSize < DescribeEnd() || m_binding->type.describe == nullptr) {
            return {};
        }
        struct Call {
            const Binding* binding;
            AeGraphNodeView view;
        } call{m_binding.get(), AeGraphNodeView{&node}};
        const std::string text = TextOut(
            [](void* raw, char* buffer, const std::uint32_t capacity) {
                const auto* c = static_cast<Call*>(raw);
                return c->binding->type.describe(c->binding->type.user, &c->view, buffer, capacity);
            },
            &call);
        return Scene::ParseAnimationExternalFields(text);
    }
    [[nodiscard]] std::unique_ptr<Scene::IAnimationExternalNodeInstance> Create(const Scene::AnimationGraphNode& node) const override {
        std::shared_lock callGuard(m_binding->calls);
        if (!m_binding->alive.load()) {
            return nullptr;
        }
        const AeGraphNodeView view{&node};
        void* const handle = m_binding->Adopt(m_binding->type.create(m_binding->type.user, &view));
        return handle != nullptr ? std::make_unique<Instance>(m_binding, handle) : nullptr;
    }

private:
    std::shared_ptr<Binding> m_binding;
};

AeResult RegisterNodeType(const AeHost* host, const AeGraphNodeType* type) {
    Plugins::PluginHostContext* const context = Plugins::PluginHostContext::From(host);
    if (context == nullptr || !context->HasCapability(AE_CAPABILITY_RUNTIME_GRAPH)) {
        return AE_ERR_DENIED;
    }
    if (context->IsShuttingDown()) {
        return AE_ERR_SHUTTING_DOWN;
    }
    if (type == nullptr || type->structSize < kRequiredTypeSize || type->typeName == nullptr || *type->typeName == '\0' ||
        type->validate == nullptr || type->create == nullptr || type->clone == nullptr || type->destroy == nullptr ||
        type->step == nullptr) {
        return AE_ERR_INVALID_ARGUMENT;
    }
    auto binding = std::make_shared<Binding>();
    // Older plugins may only provide the original prefix. Read only complete advertised fields.
    std::memcpy(&binding->type, type, kRequiredTypeSize);
    if (type->structSize >= DescribeEnd()) {
        binding->type.describe = type->describe;
    }
    constexpr auto flagsEnd = offsetof(AeGraphNodeType, flags) + sizeof(AeGraphNodeType::flags);
    if (type->structSize >= flagsEnd) {
        binding->type.flags = type->flags;
    }
    constexpr auto modifyPoseEnd = offsetof(AeGraphNodeType, modifyPose) + sizeof(AeGraphNodeType::modifyPose);
    if (type->structSize >= modifyPoseEnd) {
        binding->type.modifyPose = type->modifyPose;
    } else if ((binding->type.flags & ~std::uint64_t{AE_GRAPH_NODE_HIDE_FROM_PALETTE}) != 0U) {
        // The pre-merge experimental descriptor put a callback in the upstream flags slot.
        // Refuse reserved flags in that old layout instead of registering an inert playback node.
        return AE_ERR_INVALID_ARGUMENT;
    }
    binding->name = type->typeName;
    // Whatever the plugin passed by pointer stays its own; the name is ours.
    binding->type.typeName = binding->name.c_str();
    if (!Scene::AnimationExternalNodes().Register(std::make_shared<NodeType>(binding))) {
        return AE_ERR_BUSY;
    }
    // Before the library goes: the type leaves the registry and every instance still alive is destroyed by the plugin.
    context->OnUnload([binding] {
        Scene::AnimationExternalNodes().Unregister(binding->name);
        binding->Retire();
    });
    return AE_OK;
}

const Scene::AnimationGraphNode* NodeOf(const AeGraphNodeView* view) {
    return view != nullptr ? view->node : nullptr;
}

const Scene::AnimationParameter* ParameterOf(const AeGraphStepContext* context, const char* name) {
    if (context == nullptr || context->parameters == nullptr || name == nullptr) {
        return nullptr;
    }
    const auto it = std::ranges::find_if(*context->parameters, [name](const Scene::AnimationParameter& parameter) {
        return parameter.name == name;
    });
    return it == context->parameters->end() ? nullptr : &*it;
}

const Scene::AnimationExternalParameter* SettingOf(const AeGraphNodeView* view, const char* name) {
    const Scene::AnimationGraphNode* node = NodeOf(view);
    if (node == nullptr || name == nullptr) {
        return nullptr;
    }
    const auto it = std::ranges::find_if(node->externalParameters,
                                         [name](const Scene::AnimationExternalParameter& setting) { return setting.name == name; });
    return it == node->externalParameters.end() ? nullptr : &*it;
}

std::uint32_t SettingCount(const AeGraphNodeView* view) {
    const Scene::AnimationGraphNode* node = NodeOf(view);
    return node != nullptr ? static_cast<std::uint32_t>(node->externalParameters.size()) : 0U;
}

std::uint32_t SettingName(const AeGraphNodeView* view, const std::uint32_t index, char* buffer, const std::uint32_t capacity,
                          std::int32_t* kind) {
    const Scene::AnimationGraphNode* node = NodeOf(view);
    if (node == nullptr || index >= node->externalParameters.size()) {
        return 0U;
    }
    const Scene::AnimationExternalParameter& setting = node->externalParameters[index];
    if (kind != nullptr) {
        switch (setting.kind) {
        case Scene::AnimationExternalValueKind::Bool:
            *kind = AE_GRAPH_SETTING_BOOL;
            break;
        case Scene::AnimationExternalValueKind::Text:
            *kind = AE_GRAPH_SETTING_TEXT;
            break;
        default:
            *kind = AE_GRAPH_SETTING_FLOAT;
            break;
        }
    }
    return CopyOut(setting.name, buffer, capacity);
}

AeResult SettingNumber(const AeGraphNodeView* view, const char* name, double* value) {
    const Scene::AnimationExternalParameter* setting = SettingOf(view, name);
    if (value == nullptr) {
        return AE_ERR_INVALID_ARGUMENT;
    }
    if (setting == nullptr || setting->kind == Scene::AnimationExternalValueKind::Text) {
        return AE_ERR_NOT_FOUND;
    }
    *value = setting->kind == Scene::AnimationExternalValueKind::Bool ? (setting->value >= 0.5F ? 1.0 : 0.0) : setting->value;
    return AE_OK;
}

std::uint32_t SettingText(const AeGraphNodeView* view, const char* name, char* buffer, const std::uint32_t capacity) {
    const Scene::AnimationExternalParameter* setting = SettingOf(view, name);
    if (setting == nullptr || setting->kind != Scene::AnimationExternalValueKind::Text) {
        return 0U;
    }
    return CopyOut(setting->text, buffer, capacity);
}

std::uint32_t NodeName(const AeGraphNodeView* view, char* buffer, const std::uint32_t capacity) {
    const Scene::AnimationGraphNode* node = NodeOf(view);
    return node != nullptr ? CopyOut(node->name, buffer, capacity) : 0U;
}

AeResult ParameterNumber(const AeGraphStepContext* context, const char* name, double* value) {
    const Scene::AnimationParameter* parameter = ParameterOf(context, name);
    if (value == nullptr) {
        return AE_ERR_INVALID_ARGUMENT;
    }
    if (parameter == nullptr || parameter->type == Scene::AnimationParameterType::Vector3) {
        return AE_ERR_NOT_FOUND;
    }
    *value = parameter->value;
    return AE_OK;
}

AeResult ParameterVector(const AeGraphStepContext* context, const char* name, float* xyz) {
    const Scene::AnimationParameter* parameter = ParameterOf(context, name);
    if (xyz == nullptr) {
        return AE_ERR_INVALID_ARGUMENT;
    }
    if (parameter == nullptr || parameter->type != Scene::AnimationParameterType::Vector3) {
        return AE_ERR_NOT_FOUND;
    }
    xyz[0] = parameter->vector.x;
    xyz[1] = parameter->vector.y;
    xyz[2] = parameter->vector.z;
    return AE_OK;
}

const AeGraphService kTable{
    {static_cast<std::uint32_t>(sizeof(AeGraphService)), AE_GRAPH_POSE_MODIFIER_VERSION},
    &RegisterNodeType,
    &SettingCount,
    &SettingName,
    &SettingNumber,
    &SettingText,
    &NodeName,
    &ParameterNumber,
    &ParameterVector,
    sizeof(AeGraphNodeType),
};

} // namespace

const AeGraphService* GraphServiceTable() noexcept {
    return &kTable;
}

} // namespace AE::PluginRuntime
