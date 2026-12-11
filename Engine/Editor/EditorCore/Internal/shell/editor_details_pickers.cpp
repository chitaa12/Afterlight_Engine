// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#include "asset_type_registry.h"
// The Details panel's asset pickers: one menu for every slot that names a file - a mesh, a
// material, a texture, an animation, a sound - in the same order everywhere:
//
//   Empty
//   (New Material)
//   ── In this project ──  the project's files of the slot's kind
//   ── Shapes ──           a MeshInstance3D's mesh only: Box, Sphere, Capsule, Cylinder, Plane
//   ──
//   Load...                the file window, on the slot's kinds (anywhere on disk)
//   Import...        the same, copied into a Content folder first
//   Show in Asset Table
#include "editor_details.h"

#include "editor.h"
#include "material_asset.h"
#include "material_graph_asset.h"

#include "prism/Application.h"
#include "prism/Menu.h"

#include <cstddef>
#include <algorithm>
#include <optional>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <set>
#include <string>
#include <system_error>
#include <utility>
#include <vector>
#include <functional>
#include <initializer_list>

namespace AE::Editor {
namespace {

[[nodiscard]] std::string Lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(),
                   [](const unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

[[nodiscard]] std::string Utf8Generic(const std::filesystem::path& path) {
    const std::u8string u8 = path.generic_u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

[[nodiscard]] bool HasExtension(const std::vector<std::string>& kinds, const std::filesystem::path& path) {
    const std::string extension = Lower(Utf8Generic(path.extension()));
    return std::any_of(kinds.begin(), kinds.end(), [&](const std::string& kind) { return Lower(kind) == extension; });
}

const std::vector<std::string> kImageSources{".png", ".jpg", ".jpeg", ".bmp", ".tga"};
const std::vector<std::string> kModelSources{".glb", ".gltf", ".fbx", ".obj"};

} // namespace

EditorDetails::PickerSpec EditorDetails::PickerSpecFor(const std::vector<std::string>& extensions) {
    PickerSpec spec;
    const auto has = [&](const char* kind) {
        return std::find(extensions.begin(), extensions.end(), std::string(kind)) != extensions.end();
    };
    if (has(".mesh")) {
        spec.title = "Mesh";
        spec.listed = {".asset", ".glb", ".gltf", ".fbx", ".obj"};
        spec.loadable = spec.listed;
        spec.assetKinds = {Asset::AssetKind::Mesh};
    } else if (has(".material")) {
        spec.title = "Material";
        spec.listed = {".astd", ".ashd"};
        spec.loadable = spec.listed;
        spec.assetKinds = {Asset::AssetKind::Material, Asset::AssetKind::Shader};
        spec.newMaterial = true;
    } else if (has(".texture")) {
        spec.title = "Texture";
        spec.listed = {".asset", ".aorm", ".png", ".jpg", ".jpeg", ".bmp", ".tga"};
        spec.loadable = spec.listed;
        spec.assetKinds = {Asset::AssetKind::Texture};
    } else if (has(".animation")) {
        spec.title = "Animation";
        spec.listed = {".acast"};
        spec.loadable = spec.listed;
        spec.assetKinds = {Asset::AssetKind::Animation};
    } else if (has(".animation-library")) {
        spec.title = "Animation Library";
        spec.listed = {".asset", ".acast"};
        spec.loadable = spec.listed;
        spec.assetKinds = {Asset::AssetKind::AnimationLibrary};
    } else if (has(".montage-library")) {
        spec.title = "Motion Montage Library";
        spec.listed = {".acast"};
        spec.loadable = spec.listed;
        spec.assetKinds = {Asset::AssetKind::MontageLibrary};
    } else if (has(".motion-montage")) {
        spec.title = "Motion Montage";
        spec.listed = {".acast"};
        spec.loadable = spec.listed;
        spec.assetKinds = {Asset::AssetKind::MotionMontage};
    } else if (has(".audio")) {
        spec.title = "Sound";
        spec.listed = {".asset", ".wav", ".ogg", ".mp3", ".flac"};
        spec.loadable = spec.listed;
        spec.assetKinds = {Asset::AssetKind::Audio};
    } else if (has(".entity")) {
        spec.title = "Entity";
        spec.listed = {".aentity", ".asset", ".aent", ".apfb", ".aeprefab"};
        spec.loadable = spec.listed;
        spec.assetKinds = {Asset::AssetKind::Prefab};
    } else if (has(".blueprint")) {
        spec.title = "Blueprint";
        spec.listed = {".acpp"};
        spec.loadable = spec.listed;
        spec.assetKinds = {Asset::AssetKind::Blueprint};
    } else if (has(".rig")) {
        spec.title = "Rig";
        spec.listed = {".arig"};
        spec.loadable = spec.listed;
        spec.assetKinds = {Asset::AssetKind::Skeleton};
    } else if (has(".shader")) {
        spec.title = "Shader";
        spec.listed = {".ashd"};
        spec.loadable = spec.listed;
        spec.assetKinds = {Asset::AssetKind::Shader};
    } else {
        spec.title = extensions.empty() ? std::string("File") : extensions.front().substr(1);
        spec.listed = extensions;
        spec.loadable = extensions;
    }
    return spec;
}

Asset::AssetGuid EditorDetails::PublishPicked(const std::filesystem::path& absolute) {
    // Raw sources are imported; already-published typed assets are registered as-is.
    if (HasExtension(kModelSources, absolute)) {
        return m_editor.PublishModelSource(absolute);
    }
    if (HasExtension(kImageSources, absolute)) {
        return m_editor.PublishTextureSource(absolute);
    }
    if (Asset::ExpectedAssetKindForPath(absolute) == Asset::AssetKind::Shader) {
        Asset::MaterialGraphAsset graph;
        if (!Asset::LoadMaterialGraphAsset(absolute, graph)) {
            return {};
        }
        return MaterialForGraph(absolute);
    }
    const Asset::AssetGuid guid = m_editor.m_services->GetAssetDatabase().Register(absolute);
    m_editor.RefreshProjectFileIndex();
    return guid;
}

Asset::AssetGuid EditorDetails::MaterialForGraph(const std::filesystem::path& graphPath) {
    Asset::IAssetDatabase& database = m_editor.m_services->GetAssetDatabase();
    const Asset::AssetGuid graphGuid = database.Register(graphPath);
    if (graphGuid == Asset::AssetGuid{}) {
        return {};
    }
    // A material beside the graph that already shows it is reused, so picking the same graph on many objects
    // shares one material (and its settings) instead of littering the folder.
    const std::filesystem::path folder = graphPath.parent_path();
    std::error_code error;
    for (const char* const extension : {".astd"}) {
        const std::filesystem::path sameName = folder / (graphPath.stem().string() + extension);
        Asset::MaterialAsset existing{};
        error.clear();
        if (std::filesystem::is_regular_file(sameName, error) && Asset::LoadMaterialAsset(sameName, existing) &&
            existing.shaderGraph == graphGuid) {
            const Asset::AssetGuid reused = database.Register(sameName);
            m_editor.RefreshProjectFileIndex();
            return reused;
        }
    }
    const std::filesystem::path path = Editor::MakeUniqueContentPath(folder, graphPath.stem().string(), ".astd");
    Asset::MaterialAsset material{};
    material.shaderGraph = graphGuid;
    if (!Asset::SaveMaterialAsset(material, path)) {
        m_editor.m_contentStatusMessage = "Could not make a material for " + graphPath.filename().string() + ".";
        return {};
    }
    const Asset::AssetGuid guid = database.Register(path);
    m_editor.RefreshProjectFileIndex();
    return guid;
}

std::filesystem::path EditorDetails::PathOfGuid(const Asset::AssetGuid guid) const {
    if (guid == Asset::AssetGuid{}) {
        return {};
    }
    return m_editor.m_services->GetAssetDatabase().Resolve(guid);
}

void EditorDetails::ShowPicker(const PickerSpec& spec, PickerActions actions, const prism::Rect anchor) {
    const Asset::ProjectFileSnapshot snapshot = m_editor.m_services->GetProjectFileIndex().GetSnapshot();
    // The pick lands on the object the menu was opened for, even if the selection moved meanwhile
    // (the file window stays open while the author looks around).
    const Scene::Entity target = m_editor.GetSelectedEntity();
    const auto onTarget = [this, target](std::function<void()> run) {
        return [this, target, run = std::move(run)] {
            if (target != Scene::kInvalidEntity && m_editor.GetSelectedEntity() != target &&
                m_editor.IsDocumentEntity(target)) {
                m_editor.SelectEntity(target);
            }
            run();
        };
    };
    auto shared = std::make_shared<PickerActions>(std::move(actions));

    std::vector<prism::MenuItem> items;
    items.push_back(prism::MenuItem::Item("Empty", onTarget([shared] {
        if (shared->empty) {
            shared->empty();
        }
    })));
    for (std::size_t index = 0U; index < shared->extras.size(); ++index) {
        items.push_back(prism::MenuItem::Item(shared->extras[index].first, onTarget([shared, index] { shared->extras[index].second(); })));
    }
    if (spec.newMaterial) {
        // A new material in the Asset Table's folder, of the kind asked for, assigned at once.
        struct Kind final { const char* label; const char* stem; Asset::MaterialKind kind; };
        static constexpr Kind kKinds[] = {
            {"New Standard Material", "M_Standard", Asset::MaterialKind::Standard},
            {"New ORM Material", "M_ORM", Asset::MaterialKind::Orm},
            {"New Shader Material", "M_Shader", Asset::MaterialKind::Shader},
        };
        for (const Kind& kind : kKinds) {
            items.push_back(prism::MenuItem::Item(kind.label, onTarget([this, shared, kind] {
                const Asset::ProjectFileSnapshot now = m_editor.m_services->GetProjectFileIndex().GetSnapshot();
                const std::filesystem::path folder = now.contentRoot / m_editor.m_assetTableDirectory;
                std::error_code error;
                std::filesystem::create_directories(folder, error);
                const std::filesystem::path path = Editor::MakeUniqueContentPath(folder, kind.stem, ".astd");
                Asset::MaterialAsset material{};
                material.kind = kind.kind;
                if (kind.kind == Asset::MaterialKind::Orm) {
                    material.metallic = 1.0F;
                    material.occlusionStrength = 1.0F;
                } else if (kind.kind == Asset::MaterialKind::Shader) {
                    material.useCustomShaderCode = true;
                }
                if (!Asset::SaveMaterialAsset(material, path)) {
                    m_editor.m_contentStatusMessage = "Could not create a material here.";
                    return;
                }
                m_editor.RefreshProjectFileIndex();
                if (shared->file) {
                    shared->file(path);
                }
            })));
        }
    }

    // Only pickers that list raw images need to find the published texture that replaces one.
    // In particular, opening the Mesh picker must not open every file in Content to look for textures.
    const bool listsImages = std::any_of(spec.listed.begin(), spec.listed.end(), [](const std::string& extension) {
        return std::find(kImageSources.begin(), kImageSources.end(), Lower(extension)) != kImageSources.end();
    });
    std::set<std::string> published;
    if (listsImages) {
        for (const Asset::ProjectFileEntry& file : snapshot.entries) {
            if (file.kind != Asset::ProjectFileEntryKind::File) {
                continue;
            }
            const std::string extension = Asset::NormalizeAssetPathExtension(file.relativePath);
            if ((extension == "asset" || Asset::ExpectedAssetKindForExtension(extension) == Asset::AssetKind::Texture) &&
                Asset::ExpectedAssetKindForPath(snapshot.contentRoot / file.relativePath) == Asset::AssetKind::Texture) {
                published.insert(Utf8Generic(file.relativePath.parent_path() / file.relativePath.stem()));
            }
        }
    }
    std::vector<prism::MenuItem> project;
    for (const Asset::ProjectFileEntry& file : snapshot.entries) {
        if (file.kind != Asset::ProjectFileEntryKind::File || !HasExtension(spec.listed, file.relativePath)) {
            continue;
        }
        const bool imageSource = listsImages && HasExtension(kImageSources, file.relativePath);
        if (imageSource && published.contains(Utf8Generic(file.relativePath.parent_path() / file.relativePath.stem()))) {
            continue;
        }
        const std::filesystem::path absolute = snapshot.contentRoot / file.relativePath;
        const bool modelSource = Editor::IsModelSourcePath(file.relativePath);
        // Raw image and model extensions cannot carry a recognized Afterlight envelope.
        // A remaining typed candidate needs at most one header probe to find its kind.
        if (!imageSource && !modelSource && !spec.assetKinds.empty()) {
            const std::optional<Asset::AssetKind> kind = Asset::ExpectedAssetKindForPath(absolute);
            if (kind.has_value() && std::find(spec.assetKinds.begin(), spec.assetKinds.end(), *kind) == spec.assetKinds.end()) {
                continue;
            }
        }
        if (modelSource && spec.title == "Mesh") {
            // An animation-only file has no mesh to show.
            if (const EditorModelSourceInfo* info = m_editor.FindModelSourceInfo(file.relativePath); info != nullptr && info->animationOnly) {
                continue;
            }
        }
        const bool isCurrent = !shared->current.empty() &&
                               (shared->current == absolute ||
                                (modelSource && shared->current == m_editor.GetImportedModelPath(file.relativePath)));
        prism::MenuItem item = prism::MenuItem::Check(Utf8Generic(file.relativePath), isCurrent, onTarget([shared, absolute] {
            if (shared->file) {
                shared->file(absolute);
            }
        }));
        project.push_back(std::move(item));
    }
    items.push_back(prism::MenuItem::Sep());
    if (project.empty()) {
        items.push_back(prism::MenuItem::Item("No " + Lower(spec.title) + " in this project yet", {}).disabled());
    } else if (project.size() <= 14U) {
        for (prism::MenuItem& item : project) {
            items.push_back(std::move(item));
        }
    } else {
        items.push_back(prism::MenuItem::Sub("In this project (" + std::to_string(project.size()) + ")", std::move(project)));
    }

    if (spec.shapes && shared->shape) {
        items.push_back(prism::MenuItem::Sep());
        struct Shape final { const char* label; Scene::PrimitiveMeshKind kind; };
        static constexpr Shape kShapes[] = {
            {"Box", Scene::PrimitiveMeshKind::Cube},
            {"Sphere", Scene::PrimitiveMeshKind::UVSphere},
            {"Capsule", Scene::PrimitiveMeshKind::Capsule},
            {"Cylinder", Scene::PrimitiveMeshKind::Cylinder},
            {"Plane", Scene::PrimitiveMeshKind::Plane},
            {"Quad", Scene::PrimitiveMeshKind::Quad},
            {"Prism", Scene::PrimitiveMeshKind::Prism},
            {"Pyramid", Scene::PrimitiveMeshKind::Pyramid},
            {"Cone", Scene::PrimitiveMeshKind::Cone},
            {"Torus", Scene::PrimitiveMeshKind::Torus},
        };
        for (const Shape& shape : kShapes) {
            const bool isCurrent = shared->currentShape.has_value() && *shared->currentShape == shape.kind;
            prism::MenuItem item = prism::MenuItem::Check(std::string(shape.label) + " (shape)", isCurrent,
                                                          onTarget([shared, kind = shape.kind] { shared->shape(kind); }));
            items.push_back(std::move(item));
        }
    }

    items.push_back(prism::MenuItem::Sep());
    const std::filesystem::path start = !shared->current.empty() ? shared->current.parent_path() : snapshot.contentRoot;
    items.push_back(prism::MenuItem::Item("Load...", [this, spec, shared, start, onTarget] {
        FilePickerRequest request;
        request.mode = FilePickerMode::Open;
        request.title = "Load " + spec.title;
        request.extensions = spec.loadable;
        if (spec.assetKinds.size() == 1U && spec.assetKinds.front() == Asset::AssetKind::AnimationLibrary) {
            request.requiredAssetKind = Asset::AssetKind::AnimationLibrary;
        }
        request.startDirectory = start;
        request.onPick = [this, spec, shared, onTarget](const std::filesystem::path& picked) {
            const std::optional<Asset::AssetKind> kind = Asset::ExpectedAssetKindForPath(picked);
            if (kind.has_value() && !spec.assetKinds.empty() &&
                std::find(spec.assetKinds.begin(), spec.assetKinds.end(), *kind) == spec.assetKinds.end()) {
                m_editor.m_contentStatusMessage = "That file is not a " + spec.title + " asset.";
                return;
            }
            onTarget([shared, picked] {
                if (shared->file) {
                    shared->file(picked);
                }
            })();
        };
        m_editor.OpenFilePicker(std::move(request));
    }));
    items.push_back(prism::MenuItem::Item("Import...", [this, spec, shared, onTarget] {
        FilePickerRequest request;
        request.mode = FilePickerMode::Open;
        request.title = "Import " + spec.title;
        request.extensions = spec.loadable;
        if (spec.assetKinds.size() == 1U && spec.assetKinds.front() == Asset::AssetKind::AnimationLibrary) {
            request.requiredAssetKind = Asset::AssetKind::AnimationLibrary;
        }
        request.quickImport = true;
        // Importing usually starts from outside the project: the person's own folders.
#if defined(_WIN32)
        const char* home = std::getenv("USERPROFILE");
#else
        const char* home = std::getenv("HOME");
#endif
        request.startDirectory = home != nullptr ? std::filesystem::path{home} : std::filesystem::path{};
        request.onPick = [this, spec, shared, onTarget](const std::filesystem::path& picked) {
            const std::optional<Asset::AssetKind> kind = Asset::ExpectedAssetKindForPath(picked);
            if (kind.has_value() && !spec.assetKinds.empty() &&
                std::find(spec.assetKinds.begin(), spec.assetKinds.end(), *kind) == spec.assetKinds.end()) {
                m_editor.m_contentStatusMessage = "That file is not a " + spec.title + " asset.";
                return;
            }
            onTarget([shared, picked] {
                if (shared->file) {
                    shared->file(picked);
                }
            })();
        };
        m_editor.OpenFilePicker(std::move(request));
    }));
    prism::MenuItem show = prism::MenuItem::Item("Show in Asset Table", [this, shared] {
        const Asset::ProjectFileSnapshot now = m_editor.m_services->GetProjectFileIndex().GetSnapshot();
        std::error_code error;
        const std::filesystem::path relative = std::filesystem::relative(shared->current, now.contentRoot, error);
        for (const Asset::ProjectFileEntry& file : now.entries) {
            if (!error && file.relativePath == relative) {
                m_editor.m_assetTableDirectory = file.relativePath.parent_path();
                m_editor.m_assetTableShelf.clear();
                m_editor.m_contentSelection.Clear();
                m_editor.m_selectedProjectFile = file;
                break;
            }
        }
    });
    show.enabled = !shared->current.empty();
    items.push_back(std::move(show));
    prism::showMenu(std::move(items), anchor, prism::PopupPlacement::Below);
}

} // namespace AE::Editor
