// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "editor.h"

#include "ae_file_envelope.h"
#include "i_entity_manager.h"
#include "mesh_asset.h"
#include "mesh_component.h"

#include <filesystem>
#include <memory>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>

namespace AE::Editor {
namespace {

// Small primitives and already-light models need no added scheduling delay.
constexpr std::uintmax_t kHeavyMeshBytes = 4U * 1024U * 1024U;

} // namespace

bool Editor::TryQueueHeavyMeshAssignment(const std::filesystem::path& path) {
    return TryQueueHeavyMeshOperation(path, Scene::kInvalidEntity, true);
}

bool Editor::TryQueueHeavyMeshPlacement(const std::filesystem::path& path, const Scene::Entity parent) {
    return TryQueueHeavyMeshOperation(path, parent, false);
}

std::string_view Editor::GetHeavyMeshLoadingStatus() const noexcept {
    return m_heavyMeshRequest != 0U && m_heavyMeshEntityDocument == m_entityDocumentActive
        ? std::string_view(m_heavyMeshLoadingStatus)
        : std::string_view{};
}

void Editor::CancelHeavyMeshOperation() {
    if (m_heavyMeshRequest == 0U) return;
    const EditorLoadSessionId session = std::exchange(m_heavyMeshSession, 0U);
    m_heavyMeshRequest = 0U;
    m_heavyMeshLoadingStatus.clear();
    m_loadingManager->CancelSession(session);
}

bool Editor::TryQueueHeavyMeshOperation(
    const std::filesystem::path& sourcePath, Scene::Entity parent, const bool assign) {
    // This stage is for published meshes. Raw sources use their existing import path; a
    // conversion must not be run off-thread using editor/document-owned state.
    if (sourcePath.empty()) return false;
    std::error_code error;
    const auto path = std::filesystem::absolute(sourcePath, error).lexically_normal();
    if (error || !std::filesystem::is_regular_file(path, error)) return false;
    const auto bytes = std::filesystem::file_size(path, error);
    if (error || bytes < kHeavyMeshBytes) return false;
    const auto header = Asset::ReadAeFileHeader(path);
    if (!header || header->assetType != Asset::AssetKind::Mesh) return false;

    if (!IsAuthoringCommandAllowed()) {
        m_contentStatusMessage = "Stop Play before changing a model.";
        return true;
    }
    if (m_heavyMeshRequest != 0U) {
        m_contentStatusMessage = "Another model is already loading.";
        return true;
    }
    const bool entityDocument = m_entityDocumentActive;
    const EditorLoadSessionId entitySession = m_entityLoadSession;
    const Scene::Entity target = assign ? m_selectedEntity : Scene::kInvalidEntity;
    auto& entities = m_services->GetEntityManager();
    if (assign && (!HasSingleDocumentSelection() || !IsDocumentEntity(target) ||
                   !entities.HasComponent<Scene::MeshComponent>(target))) {
        m_contentStatusMessage = "Select a mesh object first.";
        return true;
    }
    if (!assign && (parent == Scene::kInvalidEntity || !IsDocumentEntity(parent))) {
        parent = ResolveNewObjectParent();
    }
    const auto oldGuid = assign ? entities.GetComponent<Scene::MeshComponent>(target).meshGuid : Asset::AssetGuid{};
    const auto dropPoint = assign ? std::optional<Math::Vector3>{} : std::exchange(m_nextPlacementPoint, std::nullopt);
    const auto stamp = std::filesystem::last_write_time(path, error);
    if (error) {
        m_contentStatusMessage = "Could not inspect " + path.filename().string() + ".";
        return true;
    }
    const auto mesh = std::make_shared<Asset::MeshAsset>();
    const EditorLoadSessionId session = m_loadingManager->CreateSession();
    const std::string name = path.filename().string();
    const auto sourceIdentity = sourcePath.lexically_normal();
    const auto request = m_loadingManager->Submit(
        session, 110,
        [path, mesh](const EditorLoadCancellation& cancellation, const EditorLoadProgressReporter& progress) {
            if (cancellation.IsCancellationRequested()) return;
            progress.Report(EditorLoadStage::Decoding, 0.0F, "Reading model data");
            if (!Asset::LoadMeshAsset(path, *mesh)) {
                throw std::runtime_error("Could not read the model.");
            }
            if (!cancellation.IsCancellationRequested()) {
                progress.Report(EditorLoadStage::Finalizing, 0.9F, "Preparing placement");
            }
        },
        [this, path, sourceIdentity, mesh, name, session, target, parent, oldGuid, assign, entityDocument, entitySession,
         dropPoint, stamp, bytes](const EditorLoadResult& result) {
            if (m_heavyMeshSession != session || m_heavyMeshRequest == 0U) return;
            m_heavyMeshRequest = 0U;
            m_heavyMeshSession = 0U;
            m_heavyMeshLoadingStatus.clear();
            if (entityDocument && (m_entityLoadSession != entitySession || m_entityScene == nullptr)) return;
            const auto apply = [&] {
                if (result.cancelled || !IsAuthoringCommandAllowed()) {
                    m_contentStatusMessage = "Cancelled loading " + name + ".";
                    return;
                }
                if (!result.succeeded) {
                    m_contentStatusMessage = "Could not load " + name + ". " + result.error;
                    return;
                }
                const auto& active = m_services->GetEntityManager();
                if (assign && (m_selectedEntity != target || !HasSingleDocumentSelection() ||
                               !IsDocumentEntity(target) || !active.HasComponent<Scene::MeshComponent>(target) ||
                               active.GetComponent<Scene::MeshComponent>(target).meshGuid != oldGuid)) {
                    m_contentStatusMessage = "Mesh selection changed; " + name + " was not assigned.";
                    return;
                }
                if (!assign && parent != Scene::kInvalidEntity && !IsDocumentEntity(parent)) {
                    m_contentStatusMessage = "Placement target changed; " + name + " was not placed.";
                    return;
                }
                std::error_code fileError;
                const auto currentStamp = std::filesystem::last_write_time(path, fileError);
                if (fileError || currentStamp != stamp ||
                    std::filesystem::file_size(path, fileError) != bytes || fileError) {
                    m_contentStatusMessage = name + " changed while loading. Please retry.";
                    return;
                }
                m_inspectorMeshAssetCache = EntityEditorMeshCacheEntry{assign ? sourceIdentity : path, stamp, mesh};
                m_contentStatusMessage.clear();
                if (assign) {
                    const auto guid = m_services->GetAssetDatabase().Register(sourceIdentity);
                    if (guid == Asset::kInvalidAssetGuid || !SetSelectedMeshSource(guid, std::nullopt)) {
                        m_contentStatusMessage = "Could not assign " + name + ", or it is already selected.";
                    } else {
                        m_contentStatusMessage = "Assigned " + name + ".";
                    }
                } else {
                    // The original gesture's point belongs to this operation, not the next action.
                    const auto prior = std::exchange(m_nextPlacementPoint, dropPoint);
                    if (PlaceModelSource(path, parent) == Scene::kInvalidEntity && m_contentStatusMessage.empty()) {
                        m_contentStatusMessage = "Could not place " + name + ".";
                    }
                    m_nextPlacementPoint = prior;
                }
            };
            if (entityDocument) {
                EntityDocumentScope scope(*this);
                apply();
            } else {
                apply();
            }
        });
    if (request == 0U) {
        m_contentStatusMessage = "Could not queue " + name + ".";
        return true;
    }
    m_heavyMeshRequest = request;
    m_heavyMeshSession = session;
    m_heavyMeshEntityDocument = entityDocument;
    m_heavyMeshAssign = assign;
    m_heavyMeshLoadingStatus = "Loading " + name + "…";
    m_contentStatusMessage.clear();
    return true;
}

} // namespace AE::Editor
