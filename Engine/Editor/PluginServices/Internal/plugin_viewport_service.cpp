// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "plugin_services_internal.h"
#include "plugin_replay_buffer.h"
#include "plugin_view_visibility.h"
#include "abstract_animation_objects_3d.h"
#include "animation_graph_component.h"
#include "hierarchy_component.h"
#include "mesh_component.h"
#include "skeleton_3d.h"
#include "surface_instance_component.h"
#include "world_transform_component.h"

#include "editor.h"
#include "editor_host.h"
#include "plugin_host_context.h"
#include "plugin_services_editor.h"
#include "prism/EngineView.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>

namespace AE::PluginServices {

namespace {

struct ReplayMesh final {
    Scene::Entity source, replica = Scene::kInvalidEntity;
    Scene::MeshComponent mesh;
    std::optional<Scene::SurfaceInstanceComponent> surfaces;
};

struct RecordedPose final {
    double seconds = 0.0;
    std::uint64_t renderedFrame = 0U;
    Scene::WorldTransformComponent world;
    std::vector<Scene::SkeletonBonePose> bones;
    std::vector<Scene::WorldTransformComponent> meshes;
};

struct ReplayRec final {
    Scene::Entity graphOwner, root, skeleton, replica = Scene::kInvalidEntity;
    const Core::EngineServices* source = nullptr;
    Scene::Skeleton3DComponent rig;
    std::vector<ReplayMesh> meshes;
    ReplayBuffer<RecordedPose> buffer;
    AeViewportReplayRecorded callback = nullptr;
    void* user = nullptr;
    std::uint64_t displayed = 0U, applied = 0U;
    std::array<float, 3> followOffset{};
    double originTime = 0.0;
    Math::Vector3 origin{};
    bool recording = true, showRecordedTravel = false;
};

/// One view a plugin made: the widget, its studio world and what to draw in it.
struct ViewRec final {
    std::weak_ptr<prism::EngineView> widget;
    Editor::Editor::StudioPreviewSession session;
    std::vector<Editor::Editor::ViewportBone> bones;
    std::vector<Editor::Editor::ViewportPreviewLine> lines;
    Alive alive;
    std::unique_ptr<ReplayRec> replay;
};

std::vector<std::shared_ptr<ViewRec>>& Views() {
    static std::vector<std::shared_ptr<ViewRec>> views;
    return views;
}

std::shared_ptr<ViewRec> RecOf(const prism::Ref<prism::Widget>& widget) {
    for (const auto& view : Views()) {
        if (view->widget.lock() == widget) {
            return view;
        }
    }
    return nullptr;
}

AeWidget CreateView(const AeHost* host) {
    Plugins::PluginHostContext* const context = Plugins::PluginHostContext::From(host);
    if (context == nullptr || context->IsShuttingDown() || !context->HasCapability(AE_CAPABILITY_EDITOR_VIEWPORT) ||
        BoundEditor() == nullptr) {
        return 0U;
    }
    auto widget = std::make_shared<prism::EngineView>();
    // The editor draws its render target into the view's hole.
    widget->mode = prism::EngineView::Mode::Hole;
    widget->onInput = [](const prism::EngineInput&) {};
    const AeWidget handle = AdoptWidget(host, widget, kExternalWidgetKind);
    if (handle == 0U) {
        return 0U;
    }
    auto rec = std::make_shared<ViewRec>();
    rec->widget = widget;
    rec->alive = PluginAlive(host);
    Views().push_back(rec);
    return handle;
}

std::shared_ptr<ViewRec> ViewOf(const AeHost* host, const AeWidget handle) {
    Plugins::PluginHostContext* const context = Plugins::PluginHostContext::From(host);
    if (context == nullptr || !context->HasCapability(AE_CAPABILITY_EDITOR_VIEWPORT)) {
        return nullptr;
    }
    return RecOf(WidgetOfHandle(handle));
}

AeResult SetBones(const AeHost* host, const AeWidget handle, const AeViewBone* bones, const std::uint32_t count) {
    const auto view = ViewOf(host, handle);
    if (!view) {
        return AE_ERR_NOT_FOUND;
    }
    if (bones == nullptr && count > 0U) {
        return AE_ERR_INVALID_ARGUMENT;
    }
    view->bones.clear();
    view->bones.reserve(count);
    for (std::uint32_t i = 0U; i < count; ++i) {
        Editor::Editor::ViewportBone bone;
        bone.head = {bones[i].head[0], bones[i].head[1], bones[i].head[2]};
        bone.tail = {bones[i].tail[0], bones[i].tail[1], bones[i].tail[2]};
        bone.hasColour = bones[i].hasColor != 0;
        bone.colour = {bones[i].color[0], bones[i].color[1], bones[i].color[2]};
        view->bones.push_back(bone);
    }
    return AE_OK;
}

AeResult Frame(const AeHost* host, const AeWidget handle, const float* focus, const float radius) {
    const auto view = ViewOf(host, handle);
    if (!view) {
        return AE_ERR_NOT_FOUND;
    }
    if (focus == nullptr || !std::isfinite(radius) || radius <= 0.0F) {
        return AE_ERR_INVALID_ARGUMENT;
    }
    view->session.focus = {focus[0], focus[1], focus[2]};
    view->session.radius = radius;
    view->session.frameRequested = true;
    return AE_OK;
}

AeResult SetLines(const AeHost* host, const AeWidget handle, const AeViewLine* lines, const std::uint32_t count) {
    const auto view = ViewOf(host, handle);
    if (!view) {
        return AE_ERR_NOT_FOUND;
    }
    if ((lines == nullptr && count != 0U) || count > 16384U) {
        return AE_ERR_INVALID_ARGUMENT;
    }
    const auto finite = [](const float (&v)[3]) {
        return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]);
    };
    std::vector<Editor::Editor::ViewportPreviewLine> next;
    next.reserve(count);
    for (std::uint32_t i = 0U; i < count; ++i) {
        const auto& l = lines[i];
        if (!finite(l.from) || !finite(l.to) || !finite(l.color) || !std::isfinite(l.width) || l.width <= 0.0F) {
            return AE_ERR_INVALID_ARGUMENT;
        }
        next.push_back({{l.from[0], l.from[1], l.from[2]}, {l.to[0], l.to[1], l.to[2]},
                        {std::clamp(l.color[0], 0.0F, 1.0F), std::clamp(l.color[1], 0.0F, 1.0F),
                         std::clamp(l.color[2], 0.0F, 1.0F)}, std::clamp(l.width, 1.0F, 12.0F)});
    }
    view->lines = std::move(next);
    return AE_OK;
}

void Stop(ReplayRec& replay) noexcept {
    replay.recording = false;
    replay.callback = nullptr;
    replay.user = nullptr;
}

AeResult StartReplay(const AeHost* host, const AeWidget handle, const std::uint32_t index,
                     const std::uint32_t generation, const AeViewportReplayRecorded callback, void* user) {
    const auto view = ViewOf(host, handle);
    auto* editor = BoundEditor();
    if (!view || !editor || view->alive != PluginAlive(host)) return AE_ERR_NOT_FOUND;
    if (editor->GetPlayModeState() != Editor::EditorPlayModeState::Playing) return AE_ERR_FAILED;
    if (view->replay && view->replay->recording) return AE_ERR_BUSY;
    editor->EndStudioPreview(view->session);
    view->replay.reset();
    auto& live = editor->GetActiveServices();
    auto& em = live.GetEntityManager();
    const Scene::Entity owner{index, generation};
    if (!em.IsAlive(owner) || !em.HasComponent<Scene::AnimationGraphComponent>(owner)) return AE_ERR_NOT_FOUND;
    const auto driver = Scene::ResolveAnimationDriver(em, owner);
    const auto root = Scene::ResolveAnimationDriverTargetEntity(em, owner, driver);
    if (!em.IsAlive(root)) return AE_ERR_NOT_FOUND;

    auto replay = std::make_unique<ReplayRec>();
    replay->graphOwner = owner;
    replay->root = root;
    replay->source = &live;
    replay->callback = callback;
    replay->user = user;
    auto& graph = live.GetSceneGraph();
    std::vector<Scene::Entity> queue{root};
    constexpr std::size_t kMaximumEntities = 4096U, kMaximumMeshes = 16U;
    for (std::size_t next = 0U; next < queue.size(); ++next) {
        const auto entity = queue[next];
        if (em.HasComponent<Scene::Skeleton3DComponent>(entity)) {
            // More than one rig would need the renderer's multi-rig binding state. Don't show
            // secondary rigs on the wrong skeleton under the guise of exact replay.
            if (replay->skeleton != Scene::kInvalidEntity) return AE_ERR_UNSUPPORTED;
            replay->skeleton = entity;
            const auto& rig = em.GetComponent<Scene::Skeleton3DComponent>(entity);
            if (!rig.enabled || rig.bones.empty() || rig.bones.size() > Scene::kMaximumSkeletonBones) return AE_ERR_UNSUPPORTED;
            replay->rig.skeletonAssetPath = rig.skeletonAssetPath;
            replay->rig.bones = rig.bones;
        }
        if (em.HasComponent<Scene::MeshComponent>(entity)) {
            const auto& mesh = em.GetComponent<Scene::MeshComponent>(entity);
            if (mesh.meshGuid != Asset::kInvalidAssetGuid && mesh.visibilityLayers != 0U) {
                if (replay->meshes.size() == kMaximumMeshes) return AE_ERR_UNSUPPORTED;
                ReplayMesh copy{entity, Scene::kInvalidEntity, mesh, {}};
                if (em.HasComponent<Scene::SurfaceInstanceComponent>(entity)) {
                    copy.surfaces = em.GetComponent<Scene::SurfaceInstanceComponent>(entity);
                }
                replay->meshes.push_back(std::move(copy));
            }
        }
        const auto children = graph.GetCachedChildren(em, entity);
        if (queue.size() + children.size() > kMaximumEntities) return AE_ERR_UNSUPPORTED;
        queue.insert(queue.end(), children.begin(), children.end());
    }
    if (replay->skeleton == Scene::kInvalidEntity) return AE_ERR_NOT_FOUND;
    view->replay = std::move(replay);
    return AE_OK;
}

AeResult StopReplay(const AeHost* host, const AeWidget handle) {
    const auto view = ViewOf(host, handle);
    if (!view || !view->replay || view->alive != PluginAlive(host)) return AE_ERR_NOT_FOUND;
    Stop(*view->replay);
    return AE_OK;
}

AeResult ShowReplay(const AeHost* host, const AeWidget handle, const std::uint64_t ordinal, AeViewportReplayInfo* out) {
    const auto view = ViewOf(host, handle);
    if (!view || !view->replay || view->alive != PluginAlive(host)) return AE_ERR_NOT_FOUND;
    if (!out) return AE_ERR_INVALID_ARGUMENT;
    auto& replay = *view->replay;
    const auto* pose = replay.buffer.Find(ordinal, replay.displayed);
    replay.followOffset = pose ? std::array{pose->world.worldPosition.x - replay.origin.x,
                                            pose->world.worldPosition.y - replay.origin.y,
                                            pose->world.worldPosition.z - replay.origin.z}
                               : std::array<float, 3>{};
    *out = {replay.buffer.Oldest(), replay.buffer.Newest(), replay.displayed, pose ? pose->renderedFrame : 0U,
            pose ? pose->seconds : 0.0, replay.recording ? 1 : 0, static_cast<std::uint32_t>(replay.rig.bones.size()),
            static_cast<std::uint32_t>(replay.meshes.size())};
    return AE_OK;
}

AeResult SetReplayTrajectories(const AeHost* host, const AeWidget handle, const AeViewLine* prediction,
                               const std::uint32_t count, const std::int32_t showRecordedTravel) {
    const auto view = ViewOf(host, handle);
    if (!view || !view->replay || view->alive != PluginAlive(host)) return AE_ERR_NOT_FOUND;
    if (const auto result = SetLines(host, handle, prediction, count); result != AE_OK) return result;
    view->replay->showRecordedTravel = showRecordedTravel != 0;
    return AE_OK;
}

Scene::TransformComponent PreviewTransform(const Scene::WorldTransformComponent& world, const Math::Vector3& origin) {
    Scene::TransformComponent pose;
    pose.localPosition = {world.worldPosition.x - origin.x, world.worldPosition.y - origin.y, world.worldPosition.z - origin.z};
    pose.localRotation = world.worldRotation;
    pose.localScale = world.worldScale;
    return pose;
}

void ApplyReplay(ReplayRec& replay, Core::EngineServices& services) {
    if (replay.displayed == 0U || replay.applied == replay.displayed) return;
    std::uint64_t displayed = 0U;
    const auto* pose = replay.buffer.Find(replay.displayed, displayed);
    if (!pose) return;
    auto& em = services.GetEntityManager();
    auto& graph = services.GetSceneGraph();
    if (replay.replica == Scene::kInvalidEntity) {
        replay.replica = em.CreateEntity();
        graph.AttachTransform(em, replay.replica, {});
        auto initialRig = replay.rig;
        initialRig.pose = pose->bones;
        em.AddComponent<Scene::Skeleton3DComponent>(replay.replica, std::move(initialRig));
        for (std::size_t i = 0U; i < replay.meshes.size(); ++i) {
            auto& mesh = replay.meshes[i];
            mesh.replica = em.CreateEntity();
            graph.AttachTransform(em, mesh.replica, PreviewTransform(pose->meshes[i], replay.origin));
            graph.SetParent(em, mesh.replica, replay.replica);
            em.AddComponent<Scene::MeshComponent>(mesh.replica, mesh.mesh);
            if (mesh.surfaces) em.AddComponent<Scene::SurfaceInstanceComponent>(mesh.replica, *mesh.surfaces);
        }
    } else {
        em.GetComponent<Scene::Skeleton3DComponent>(replay.replica).pose = pose->bones;
        for (std::size_t i = 0U; i < replay.meshes.size(); ++i) {
            graph.SetLocalTransform(em, replay.meshes[i].replica, PreviewTransform(pose->meshes[i], replay.origin));
        }
    }
    graph.Update(em);
    replay.applied = replay.displayed;
}

std::vector<Editor::Editor::ViewportBone> ReplayBones(ReplayRec& replay) {
    std::uint64_t displayed = 0U;
    const auto* pose = replay.displayed != 0U ? replay.buffer.Find(replay.displayed, displayed) : nullptr;
    if (!pose || !replay.meshes.empty()) return {};
    std::vector<Scene::WorldTransformComponent> world;
    std::vector<Editor::Editor::ViewportBone> lines;
    const auto root = Scene::MakeWorldTransformFromLocal(PreviewTransform(pose->world, replay.origin));
    for (std::size_t i = 0U; i < pose->bones.size(); ++i) {
        const auto& bone = pose->bones[i];
        const auto parent = replay.rig.bones[i].parentIndex;
        Scene::TransformComponent local;
        local.localPosition = bone.position;
        local.localRotation = bone.rotation;
        local.localScale = bone.scale;
        const auto& from = parent >= 0 && static_cast<std::size_t>(parent) < i ? world[static_cast<std::size_t>(parent)] : root;
        const auto to = Scene::ComposeWorldTransform(from, local);
        if (parent >= 0 && static_cast<std::size_t>(parent) < i) {
            Editor::Editor::ViewportBone line;
            line.head = {from.worldPosition.x, from.worldPosition.y, from.worldPosition.z};
            line.tail = {to.worldPosition.x, to.worldPosition.y, to.worldPosition.z};
            lines.push_back(line);
        }
        world.push_back(to);
    }
    return lines;
}

std::vector<Editor::Editor::ViewportPreviewLine> ReplayTrajectories(
    const ReplayRec& replay, const std::vector<Editor::Editor::ViewportPreviewLine>& prediction) {
    std::uint64_t displayed{};
    const auto* frame = replay.displayed != 0U ? replay.buffer.Find(replay.displayed, displayed) : nullptr;
    if (!frame) return {};
    std::vector<Editor::Editor::ViewportPreviewLine> lines;
    lines.reserve(prediction.size() + 32U);
    using Point = std::array<float, 3>;
    const auto worldPoint = [&](const RecordedPose& sample) -> Point {
        const auto pos = PreviewTransform(sample.world, replay.origin).localPosition;
        return {pos.x, pos.y + 0.06F, pos.z};
    };
    if (replay.showRecordedTravel) {
        constexpr double kPast = 0.65, kFuture = 1.25, kStep = 0.065;
        std::uint64_t first = displayed, last = displayed, found{};
        for (; first > replay.buffer.Oldest(); --first) {
            if (frame->seconds - replay.buffer.Find(first - 1U, found)->seconds > kPast) break;
        }
        for (; last < replay.buffer.Newest(); ++last) {
            if (replay.buffer.Find(last + 1U, found)->seconds - frame->seconds > kFuture) break;
        }
        const auto* start = replay.buffer.Find(first, found);
        Point previous = worldPoint(*start);
        double lastTime = start->seconds;
        for (auto ordinal = first + 1U; ordinal <= last; ++ordinal) {
            const auto* sample = replay.buffer.Find(ordinal, found);
            if (ordinal != displayed && ordinal != last && sample->seconds - lastTime < kStep) continue;
            const auto point = worldPoint(*sample);
            const float travelled = std::hypot(point[0] - previous[0], point[2] - previous[2]);
            if (travelled > 0.001F) lines.push_back({previous, point, {0.90F, 0.52F, 0.19F}, 3.0F});
            previous = point;
            lastTime = sample->seconds;
        }
    }

    // The scored query is rig-local and planar. Apply only the rig's horizontal heading,
    // not its bone lean or scale. Recorded travel above stays world-aligned.
    const auto forward = Scene::ResolveWorldForward(frame->world);
    const float horizontal = std::hypot(forward.x, forward.z);
    const float rightX = horizontal > 1.0e-4F ? -forward.z / horizontal : 1.0F;
    const float rightZ = horizontal > 1.0e-4F ? forward.x / horizontal : 0.0F;
    const auto centre = worldPoint(*frame);
    const auto place = [&](const Point& point) -> Point {
        return {centre[0] + rightX * point[0] - rightZ * point[2],
                centre[1] + point[1], centre[2] + rightZ * point[0] + rightX * point[2]};
    };
    for (const auto& line : prediction) {
        lines.push_back({place(line.from), place(line.to), line.colour, line.widthPixels});
    }
    return lines;
}

const AeViewportService kTable{
    {static_cast<std::uint32_t>(sizeof(AeViewportService)), 4U},
    &CreateView,
    &SetBones,
    &Frame,
    &SetLines,
    &StartReplay,
    &StopReplay,
    &ShowReplay,
    &SetReplayTrajectories,
};

} // namespace

const AeViewportService* ViewportServiceTable() noexcept {
    return &kTable;
}

void CapturePluginReplayFrame(Editor::Editor& editor, const std::uint64_t renderedFrame, const double timeSeconds) {
    auto& live = editor.GetActiveServices();
    auto& em = live.GetEntityManager();
    bool resolvedLateTransforms = false;
    for (const auto& view : Views()) {
        auto* replay = view->replay.get();
        if (!replay || !replay->recording) continue;
        if (view->widget.expired() || !view->alive->load() ||
            editor.GetPlayModeState() != Editor::EditorPlayModeState::Playing || replay->source != &live ||
            !em.IsAlive(replay->graphOwner) || !em.IsAlive(replay->skeleton) ||
            !em.HasComponent<Scene::WorldTransformComponent>(replay->skeleton) ||
            !em.HasComponent<Scene::Skeleton3DComponent>(replay->skeleton)) {
            Stop(*replay);
            continue;
        }
        const auto& rig = em.GetComponent<Scene::Skeleton3DComponent>(replay->skeleton);
        if (!rig.enabled || rig.bones != replay->rig.bones) {
            Stop(*replay);
            continue;
        }
        // Gameplay scripts run after EngineCore's normal transform update. The native
        // viewport can resolve these changes when it draws, but the recorder samples just
        // before that. Resolve dirty world caches once, rather than dropping moving frames.
        const auto dirtyWorld = [&em](const Scene::Entity entity) {
            return em.IsAlive(entity) && em.HasComponent<Scene::WorldTransformComponent>(entity) &&
                   em.GetComponent<Scene::WorldTransformComponent>(entity).dirty;
        };
        if (!resolvedLateTransforms &&
            (dirtyWorld(replay->skeleton) || std::any_of(replay->meshes.begin(), replay->meshes.end(),
                [&dirtyWorld](const ReplayMesh& mesh) { return dirtyWorld(mesh.source); }))) {
            live.GetSceneGraph().Update(em);
            resolvedLateTransforms = true;
        }
        RecordedPose pose{};
        pose.renderedFrame = renderedFrame;
        pose.world = em.GetComponent<Scene::WorldTransformComponent>(replay->skeleton);
        if (pose.world.dirty || !Scene::IsWorldTransformComponentValid(pose.world)) continue;
        bool valid = true;
        for (const auto& mesh : replay->meshes) {
            if (!em.IsAlive(mesh.source) || !em.HasComponent<Scene::WorldTransformComponent>(mesh.source) ||
                !em.HasComponent<Scene::MeshComponent>(mesh.source) ||
                em.GetComponent<Scene::MeshComponent>(mesh.source).meshGuid != mesh.mesh.meshGuid) {
                Stop(*replay);
                valid = false;
                break;
            }
            const auto& world = em.GetComponent<Scene::WorldTransformComponent>(mesh.source);
            if (world.dirty || !Scene::IsWorldTransformComponentValid(world)) { valid = false; break; }
            pose.meshes.push_back(world);
        }
        if (!valid) continue;
        if (replay->buffer.Newest() == 0U) {
            replay->originTime = timeSeconds;
            replay->origin = pose.world.worldPosition;
        }
        pose.seconds = timeSeconds - replay->originTime;
        pose.bones = Scene::GetSkeletonCurrentPose(rig);
        const auto bytes = sizeof(RecordedPose) + pose.bones.capacity() * sizeof(Scene::SkeletonBonePose) +
                           pose.meshes.capacity() * sizeof(Scene::WorldTransformComponent);
        const double seconds = pose.seconds;
        if (replay->buffer.Push(std::move(pose), bytes) && replay->callback) {
            replay->callback(replay->user, replay->buffer.Newest(), seconds);
        }
    }
}

void PrunePluginViews(Editor::Editor& editor) {
    // View lifetimes are independent of whether a secondary window can be presented.
    std::erase_if(Views(), [&editor](const std::shared_ptr<ViewRec>& view) {
        if (view->widget.expired() || !view->alive->load()) {
            editor.EndStudioPreview(view->session);
            return true;
        }
        return false;
    });
}

void CollectPluginViews(Editor::Editor& editor, Editor::EditorHost& host, const int window, const prism::Widget* root,
                        std::vector<Editor::EditorHost::ViewImage>& views) {
    for (const auto& view : Views()) {
        const auto widget = view->widget.lock();
        if (!widget || !view->alive->load() || !IsPluginViewVisible(*widget, root)) {
            continue;
        }
        const prism::Rect rect = widget->rect();
        if (rect.w < 1.0F || rect.h < 1.0F) {
            continue;
        }
        const Editor::EditorViewportInput input = host.CaptureViewInput(window, rect);
        const float scale =
            std::isfinite(input.dpiScale) && input.dpiScale > 0.0F ? std::clamp(input.dpiScale, 0.25F, 8.0F) : 1.0F;
        Math::Vector2 used{0.0F, 0.0F};
        view->session.overlay.studioInfiniteFloor = view->replay != nullptr;
        view->session.overlay.studioFollowOffset = view->replay ? view->replay->followOffset : std::array<float, 3>{};
        const std::uint64_t texture = editor.RenderStudioPreview(
            view->session, Math::Vector2{std::max(1.0F, std::floor(rect.w * scale)), std::max(1.0F, std::floor(rect.h * scale))},
            used, input, view->replay ? ReplayBones(*view->replay) : view->bones,
            view->replay ? ReplayTrajectories(*view->replay, view->lines) : view->lines,
            [view](Core::EngineServices& services) {
                if (view->replay) ApplyReplay(*view->replay, services);
            });
        host.ApplyViewCursor(window, input);
        if (texture != 0U && used.x > 0.0F && used.y > 0.0F) {
            Editor::EditorHost::ViewImage image{};
            image.rect = prism::Rect{std::floor(rect.x), std::floor(rect.y), used.x / scale, used.y / scale};
            image.texture = static_cast<std::uint32_t>(texture);
            image.usedWidth = used.x;
            image.usedHeight = used.y;
            image.textureWidth = used.x;
            image.textureHeight = used.y;
            views.push_back(image);
        }
    }
}

} // namespace AE::PluginServices
