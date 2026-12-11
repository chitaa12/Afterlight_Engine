// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#include "montage_viewport.h"

#include <algorithm>
#include <cstdint>
#include <utility>
#include <vector>

#include "engine_services.h"

namespace AE::App::Viewports {
namespace {

// A quiet checker keeps foot placement readable. The tiles stay anchored in world space
// while the existing prototype floor renderer recentres only its draw coverage.
constexpr ae::render::PrototypeFloorSettings kReplayFloor{
    .tileDark{0.30F, 0.33F, 0.37F},
    .tileLight{0.34F, 0.37F, 0.41F},
    .minorLine{0.39F, 0.42F, 0.46F},
    .majorLine{0.45F, 0.49F, 0.53F},
    .blockLine{0.51F, 0.55F, 0.60F},
    .horizonColor{0.26F, 0.29F, 0.33F},
};
constexpr ae::render::StudioSettings kReplaySky{
    .skyZenith{0.36F, 0.42F, 0.51F},
    .skyHorizon = kReplayFloor.horizonColor,
    .ground = kReplayFloor.horizonColor,
};

} // namespace

MontageViewport::MontageViewport(Editor::Editor& editor, Core::EngineServices& services, const bool directOrbit)
    : m_editor(editor), m_surface(services), m_directOrbit(directOrbit) {
    if (m_directOrbit) {
        auto& settings = m_studioCamera.Camera().Settings();
        settings.allowFullOrbit = false;
        settings.pitchMin = 0.0F; // Keep the studio floor from obscuring the actors.
        settings.pitchMax = 1.48F;
    }
}

std::uint64_t MontageViewport::Render(const Math::Vector2& availableSize,
                                            Math::Vector2& outUsedSize,
                                            const Editor::Editor::ViewportOverlayState& overlayState) {
    const int width = std::max(1, static_cast<int>(availableSize.x));
    const int height = std::max(1, static_cast<int>(availableSize.y));
    if (!m_surface.PrepareFrame(width, height)) {
        return 0U;
    }

    m_surface.SetShadingMode(overlayState.shadingMode);
    m_surface.ApplyAxisPalette(m_editor, overlayState);
    m_studioCamera.ApplyStudioFraming(overlayState);
    if (m_directOrbit) {
        const auto& input = overlayState.input;
        if (const auto delta = m_orbitInput.Update(input, availableSize)) {
            m_studioCamera.Camera().Orbit(delta->x, delta->y);
            input.RequestCursor(Editor::EditorViewportInput::Cursor::Hand);
        }
    }
    // The Android host sends two-finger pinch here as fractional wheel notches.
    m_studioCamera.HandleWheelDolly(overlayState.input);

    auto& renderPass = m_surface.RenderPass();
    renderPass.Settings().viewEnvironment = false;
    renderPass.Settings().viewGrid = false;
    ViewportStudioCamera::UploadBoneOverlays(renderPass, overlayState);
    std::vector<ae::gizmo::GizmoLine> lines;
    lines.reserve(overlayState.previewLines.size());
    for (const auto& line : overlayState.previewLines) {
        lines.push_back({{line.from[0], line.from[1], line.from[2]},
                         {line.to[0], line.to[1], line.to[2]},
                         {line.colour[0], line.colour[1], line.colour[2]}, line.widthPixels});
    }
    renderPass.SetColliderWireframes(std::move(lines));
    renderPass.SetCameraFrustumMesh({});

    m_surface.ApplyPreviewLighting(overlayState, true);

    const ae::integration::EditorMeshLayerResult meshResult =
        m_surface.RenderSceneMeshLayer(m_studioCamera.Camera(), width, height);

    m_studioCamera.ExportCameraForHost(overlayState, width, height);
    outUsedSize = Math::Vector2{static_cast<float>(width), static_cast<float>(height)};

    const GLint previousFbo = m_surface.BeginPass(width, height);
    const ae::render::StudioBackdropRenderer* const studio = m_surface.StudioBackdrop();
    if (studio != nullptr && overlayState.studioInfiniteFloor) {
        studio->DrawBackdrop(m_studioCamera.Camera(), width, height, kReplaySky);
    } else if (studio != nullptr) {
        studio->DrawBackdrop(m_studioCamera.Camera(), width, height);
    } else {
        renderPass.RenderBackground(false);
    }
    m_surface.BlitMeshLayer(meshResult, m_studioCamera.Camera(), width, height);
    if (studio != nullptr && overlayState.studioInfiniteFloor) {
        studio->DrawPrototypeFloor(m_studioCamera.Camera(), width, height, kReplayFloor);
    } else if (studio != nullptr) {
        studio->DrawFloor(m_studioCamera.Camera(), width, height);
    }
    renderPass.RenderOverlay(m_studioCamera.Camera(), width, height);
    return m_surface.EndPassAndResolve(width, height, previousFbo);
}

} // namespace AE::App::Viewports
