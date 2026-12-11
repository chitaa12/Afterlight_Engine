// Copyright (c) 2026 Westward Studio. All Rights Reserved.

// The studio preview a plugin's editor window can own: a world of its own beside the level (so the level is never
// touched), the studio view (sky, ground and floor with fog) and the bones the plugin hands in each frame.

#include "editor.h"

#include "engine_services.h"

#include <algorithm>
#include <utility>

namespace AE::Editor {

std::uint64_t Editor::RenderStudioPreview(StudioPreviewSession& session, const Math::Vector2& size,
                                          Math::Vector2& outUsed, const EditorViewportInput& input,
                                          std::vector<ViewportBone> bones, std::vector<ViewportPreviewLine> lines,
                                          const std::function<void(Core::EngineServices&)>& prepare) {
    outUsed = Math::Vector2{0.0F, 0.0F};
    if (!m_viewports.studio || !m_documentSceneFactory) {
        return 0U;
    }
    if (session.scene == nullptr) {
        session.scene = std::shared_ptr<Core::DocumentScene>(m_documentSceneFactory());
        if (session.scene == nullptr) {
            return 0U;
        }
        session.frameRequested = true;
    }
    ViewportOverlayState& state = session.overlay;
    if (session.frameRequested) {
        state.studioTarget = session.focus;
        state.studioRadius = std::max(0.2F, session.radius);
        ++state.studioFramingSerial;
        session.frameRequested = false;
    }
    // Only the services are borrowed; the level's selection and dirty flag come back as they were.
    Core::EngineServices* const services = m_services;
    const std::vector<Scene::Entity> selected = m_selectedEntities;
    const Scene::Entity selectedEntity = m_selectedEntity;
    const bool dirty = m_sceneDirty;
    m_services = &session.scene->GetServices();
    m_selectedEntities.clear();
    m_selectedEntity = Scene::kInvalidEntity;
    const auto restore = [&] {
        m_services = services;
        m_selectedEntities = selected;
        m_selectedEntity = selectedEntity;
        m_sceneDirty = dirty;
    };
    std::uint64_t texture = 0U;
    try {
        if (prepare) prepare(*m_services);
        state.studioView = true;
        state.entityAuthoringView = false;
        state.gameWorkspaceActive = false;
        state.hostDrawsGizmos = false;
        state.pointerOverOverlay = false;
        state.colliderLines.clear();
        state.bones = std::move(bones);
        state.previewLines = std::move(lines);
        state.input = input;
        texture = m_viewports.studio(size, outUsed, state);
        if (state.input.cursorRequested) {
            input.RequestCursor(state.input.requestedCursor);
        }
    } catch (...) {
        restore();
        throw;
    }
    restore();
    return texture;
}

void Editor::EndStudioPreview(StudioPreviewSession& session) {
    if (session.scene != nullptr && m_documentSceneClosing) {
        m_documentSceneClosing(session.scene->GetServices());
    }
    session.scene.reset();
    session.overlay.bones.clear();
    session.overlay.previewLines.clear();
    session.frameRequested = true;
}

} // namespace AE::Editor
