#include <android_native_app_glue.h>
#include <android/asset_manager.h>
#include <android/log.h>
#include <filesystem>
#include <array>
#include <optional>
#include <sstream>
#include "project_launcher.h"
#include <fstream>
#include <memory>
#include <sys/stat.h>
#include <string>
#include <stdexcept>
#include "engine_core.h"
#include "engine_services.h"
#include "i_entity_manager.h"
#include "i_asset_manager.h"
#include "i_scene_graph.h"
#include "camera_component.h"
#include "transform_component.h"
#include "primitive_mesh_component.h"
#include "ui_text_component.h"
#include "android_motion_event.h"
#include "android_window_manager.h"
#include "gl_render_device.h"
#include "i_renderer_3d.h"

namespace {
std::filesystem::path cookedProject;
struct Host {
    android_app* app = nullptr;
    std::unique_ptr<AE::Core::EngineCore> engine;
    std::unique_ptr<AE::Input::AndroidTouchRouter> touch;
    AE::Scene::Entity cube = AE::Scene::kInvalidEntity;
    AE::Scene::Entity label = AE::Scene::kInvalidEntity;
    bool resumed = false;
    bool focused = false;
    bool failed = false;
    bool frameReported = false;
    std::uint64_t presentationBaseline = 0U;
    unsigned frameAttempts = 0U;
    bool previousTouch = false;
    /// Marks the runtime as failed with a reason that survives in logcat.
    ///
    /// Every failure path ends the same way for the user: the window stays black, because there is
    /// no engine left to draw into it. Diagnosing that from a phone meant reading a wall of logcat
    /// and guessing which line mattered. One marker, printed exactly once per failure, is what the
    /// smoke script greps for and what a bug report can quote.
    void Fail(const char* reason) {
        // The first failure is the one that matters: a later one is a consequence of it, and a stack
        // of markers would bury the run's actual cause.
        if (failed) return;
        failed = true;
        __android_log_print(ANDROID_LOG_ERROR, "AfterlightEngine", "AE_ANDROID_FAILED %s", reason);
    }
    void Cancel() {
        if (touch) AE::Input::CancelAndroidInput(*touch, engine->GetServices().GetMobileGestureSystem());
    }
    void ResetPresentationProof() {
        frameReported = false;
        if (engine) {
            auto* window = dynamic_cast<AE::Window::AndroidWindowManager*>(&engine->GetServices().GetWindowManager());
            if (window != nullptr) presentationBaseline = window->GetPresentationCount();
        }
    }
    void Focus(bool value) {
        focused = value;
        __android_log_print(ANDROID_LOG_INFO, "AfterlightEngine", "AE_ANDROID_FOCUS %d", value ? 1 : 0);
        if (engine) {
            auto* window = dynamic_cast<AE::Window::AndroidWindowManager*>(&engine->GetServices().GetWindowManager());
            if (window != nullptr) window->SetFocused(value);
        }
        if (!value) Cancel();
    }
    void Stop() {
        Cancel(); touch.reset();
        if (engine) { engine->Shutdown(); engine.reset(); }
    }
    bool recoveryAttempted = false;
    void RecoverGraphics() {
        Stop();
        cube = label = AE::Scene::kInvalidEntity;
        presentationBaseline = frameAttempts = 0U;
        frameReported = previousTouch = false;
        if (recoveryAttempted) { Fail("repeated EGL context loss"); return; }
        recoveryAttempted = true;
        Start();
    }
    void UpdateDemo() {
        auto& services = engine->GetServices();
        auto& entities = services.GetEntityManager();
        const auto snapshot = services.GetMobileInputSystem().GetSnapshot();
        bool touched = false;
        for (const auto& contact : snapshot.touches) touched = touched || contact.active;
        if (previousTouch != touched) {
            __android_log_print(ANDROID_LOG_INFO, "AfterlightEngine", "AE_ANDROID_TOUCH_APPLIED active=%d", touched ? 1 : 0);
            previousTouch = touched;
        }
        if (cube != AE::Scene::kInvalidEntity) entities.GetComponent<AE::Scene::PrimitiveMeshComponent>(cube).baseColor = touched
            ? AE::Math::Vector3{0.1F, 0.9F, 0.4F} : AE::Math::Vector3{0.2F, 0.5F, 0.9F};
        const auto diagnostics = services.GetRenderer3D().GetLastFrameDiagnostics();
        if (frameAttempts++ < 3U) {
            __android_log_print(ANDROID_LOG_INFO, "AfterlightEngine", "AE_ANDROID_FRAME primitives=%zu gl=%zu",
                diagnostics.primitiveDrawCallsRecorded, diagnostics.glDrawCallsIssued);
        }
        const auto* window = dynamic_cast<AE::Window::AndroidWindowManager*>(&services.GetWindowManager());
        if (!frameReported && window != nullptr && window->GetPresentationCount() > presentationBaseline &&
            diagnostics.glDrawCallsIssued > 0U) {
            __android_log_print(ANDROID_LOG_INFO, "AfterlightEngine", "AE_ANDROID_RENDERED");
            frameReported = true;
            recoveryAttempted = false;
        }
        if (label == AE::Scene::kInvalidEntity) return;
        auto& text = entities.GetComponent<AE::Scene::UITextComponent>(label);
        text.positionPixels = {16.0F, static_cast<float>(app->contentRect.top) + 28.0F};
    }
    /// The runtime's own scene: a camera, a cube and the label that says what to do with it.
    ///
    /// It is what a cooked apk falls back to when the packed project is rejected, so a build that
    /// cannot show its project still shows that the engine works - and the logcat line beside it
    /// says which of the two failed.
    void BuildDemoScene() {
        auto& entities = engine->GetServices().GetEntityManager();
        auto& graph = engine->GetServices().GetSceneGraph();
        const auto camera = entities.CreateEntity();
        AE::Scene::TransformComponent transform;
        transform.localPosition = {0.0F, 0.0F, 4.0F};
        graph.AttachTransform(entities, camera, transform);
        entities.AddComponent<AE::Scene::CameraComponent>(camera);
        engine->SetActiveCamera(camera);
        cube = entities.CreateEntity();
        graph.AttachTransform(entities, cube, {});
        entities.AddComponent<AE::Scene::PrimitiveMeshComponent>(cube);
        label = entities.CreateEntity();
        AE::Scene::UITextComponent text;
        text.text = "AfterlightEngine Android: touch the screen";
        text.positionPixels = {16.0F, 48.0F};
        text.fontSize = 18.0F;
        entities.AddComponent<AE::Scene::UITextComponent>(label, text);
    }
    void Start() {
        if (engine || app->window == nullptr || failed) return;
        try {
            AE::Core::EngineConfig config;
            config.nativeWindowHandle = app->window;
            config.renderBackendPreference = AE::Core::RenderBackendPreference::OpenGL;
            config.shadowMapResolution = 512U;
            config.ssaoEnabled = false;
            config.postProcessAAMethod = AE::Core::PostProcessAAMethod::FastApproximate;
            config.screenSpaceAAQuality = 1U;
            config.sharpeningAmount = 0.25F;
            config.ambientColor = {0.7F, 0.7F, 0.7F};
            config.shaderSourceRealDirectory = "shaders";
            config.enginePluginsDirectory = std::filesystem::path(app->activity->internalDataPath) / "Plugins";
            std::optional<AE::Pack::ProjectRuntimeSetup> setup;
            if (!cookedProject.empty()) {
                auto prepared = AE::Pack::PrepareProjectRuntime(cookedProject,config,
                    std::filesystem::path(app->activity->internalDataPath)/"user-data");
                if (prepared.setup.has_value()) {
                    setup = std::move(prepared.setup);
                } else {
                    // The content is broken, not the runtime. Refusing to start here is what turned a
                    // bad apk into an unexplained black window.
                    __android_log_print(ANDROID_LOG_ERROR, "AfterlightEngine",
                                        "AE_ANDROID_COOKED_PROJECT_REJECTED %s", prepared.message.c_str());
                }
            }
            engine = std::make_unique<AE::Core::EngineCore>(config);
            __android_log_print(ANDROID_LOG_INFO, "AfterlightEngine", "AE_ANDROID_INIT_BEGIN");
            engine->Init();
            __android_log_print(ANDROID_LOG_INFO, "AfterlightEngine", "AE_ANDROID_INIT_DONE");
            if (!engine->Load()) { Stop(); Fail("engine load failed"); return; }
            __android_log_print(ANDROID_LOG_INFO, "AfterlightEngine", "AE_ANDROID_LOAD_DONE");
            auto* graphics = dynamic_cast<AE::Render::GlRenderDevice*>(&engine->GetServices().GetRenderDevice());
            if (graphics == nullptr || !graphics->IsUsable()) throw std::runtime_error("GLES renderer unavailable");
            auto* window = dynamic_cast<AE::Window::AndroidWindowManager*>(&engine->GetServices().GetWindowManager());
            if (window != nullptr) window->SetFocused(focused);
            if (setup.has_value()) {
                const auto loaded = AE::Pack::LoadAndActivateProjectScene(*engine,*setup);
                if (loaded.IsAccepted()) {
                    __android_log_print(ANDROID_LOG_INFO,"AfterlightEngine","AE_ANDROID_COOKED_PROJECT_LOADED");
                } else {
                    __android_log_print(ANDROID_LOG_ERROR, "AfterlightEngine",
                                        "AE_ANDROID_COOKED_PROJECT_REJECTED %s", loaded.message.c_str());
                    BuildDemoScene();
                }
            } else {
                BuildDemoScene();
            }
            touch = std::make_unique<AE::Input::AndroidTouchRouter>(
                engine->GetServices().GetMobileInputSystem());
            __android_log_print(ANDROID_LOG_INFO, "AfterlightEngine", "AE_ANDROID_INITIALIZED");
        } catch (const std::exception& error) {
            __android_log_print(ANDROID_LOG_ERROR, "AfterlightEngine", "Startup failed: %s", error.what());
            Stop(); Fail(error.what());
        }
    }
};
void Command(android_app* app, int32_t command) {
    auto& host = *static_cast<Host*>(app->userData);
    switch (command) {
    case APP_CMD_INIT_WINDOW:
        if (host.engine) {
            auto* window = dynamic_cast<AE::Window::AndroidWindowManager*>(&host.engine->GetServices().GetWindowManager());
            if (window == nullptr || !window->AttachNativeWindow(app->window)) {
                __android_log_print(ANDROID_LOG_ERROR, "AfterlightEngine", "EGL context recovery failed; restarting runtime");
                host.RecoverGraphics();
            } else __android_log_print(ANDROID_LOG_INFO, "AfterlightEngine", "AE_ANDROID_SURFACE_ATTACHED");
        } else host.Start();
        break;
    case APP_CMD_TERM_WINDOW:
        host.ResetPresentationProof();
        host.Cancel();
        if (host.engine) {
            auto* window = dynamic_cast<AE::Window::AndroidWindowManager*>(&host.engine->GetServices().GetWindowManager());
            if (window != nullptr) window->DetachNativeWindow();
            __android_log_print(ANDROID_LOG_INFO, "AfterlightEngine", "AE_ANDROID_SURFACE_DETACHED");
        }
        break;
    case APP_CMD_RESUME: host.resumed = true; __android_log_print(ANDROID_LOG_INFO, "AfterlightEngine", "AE_ANDROID_RESUMED"); break;
    case APP_CMD_PAUSE: host.resumed = false; host.ResetPresentationProof(); host.Cancel(); __android_log_print(ANDROID_LOG_INFO, "AfterlightEngine", "AE_ANDROID_PAUSED"); break;
    case APP_CMD_GAINED_FOCUS: host.Focus(true); break;
    case APP_CMD_LOST_FOCUS: host.Focus(false); break;
    case APP_CMD_LOW_MEMORY:
        if (host.engine) host.engine->GetServices().GetAssetManager().CollectGarbage();
        break;
    case APP_CMD_DESTROY: host.Stop(); __android_log_print(ANDROID_LOG_INFO, "AfterlightEngine", "AE_ANDROID_DESTROYED"); break;
    default: break;
    }
}
int32_t Input(android_app* app, AInputEvent* event) {
    auto& host = *static_cast<Host*>(app->userData);
    const bool handled = host.touch && host.resumed && host.focused &&
        AE::Input::RouteAndroidMotionEvent(*host.touch, event,
            &host.engine->GetServices().GetMobileGestureSystem());
    if (handled) {
        const auto action = AMotionEvent_getAction(event) & AMOTION_EVENT_ACTION_MASK;
        if (action != AMOTION_EVENT_ACTION_MOVE)
            __android_log_print(ANDROID_LOG_INFO, "AfterlightEngine", "AE_ANDROID_TOUCH action=%d", action);
    }
    return handled ? 1 : 0;
}
void ExtractProject(android_app* app) {
    AAsset* index = AAssetManager_open(app->activity->assetManager,"project-files.txt",AASSET_MODE_BUFFER);
    if (index == nullptr) return;
    const auto length = AAsset_getLength64(index);
    if (length < 1 || length > 16*1024*1024) { AAsset_close(index); throw std::runtime_error("Invalid project index"); }
    std::string names(static_cast<std::size_t>(length),'\0');
    const auto read = AAsset_read(index,names.data(),names.size()); AAsset_close(index);
    if (read != length) throw std::runtime_error("Truncated project index");
    std::istringstream lines(names);
    std::string manifest;
    if (!std::getline(lines,manifest)) throw std::runtime_error("Missing project manifest");
    const auto safe = [](const std::filesystem::path& p) {
        if (p.empty() || p.is_absolute() || p.lexically_normal() != p) return false;
        for (const auto& part : p) if (part == ".." || part == ".") return false;
        return true;
    };
    if (!safe(manifest)) throw std::runtime_error("Invalid manifest path");
    std::string revision;
    if (auto* asset = AAssetManager_open(app->activity->assetManager, "project-content.sha256", AASSET_MODE_BUFFER)) {
        std::array<char, 64> data{};
        if (AAsset_getLength64(asset) == 64 && AAsset_read(asset, data.data(), data.size()) == 64)
            revision.assign(data.data(), data.size());
        AAsset_close(asset);
    }
    const std::filesystem::path installed = "cooked-project";
    std::string previous;
    std::ifstream("installed-project.sha256") >> previous;
    if (!revision.empty() && previous == revision && std::filesystem::is_regular_file(installed / manifest) &&
        std::filesystem::is_regular_file(installed / "cooked.json")) {
        cookedProject = std::filesystem::absolute(installed / manifest);
        return;
    }
    const std::filesystem::path stage = "cooked-project-extracting";
    std::filesystem::remove_all(stage); std::filesystem::create_directory(stage);
    std::uint64_t total = 0;
    std::size_t count = 0;
    std::string name;
    while (std::getline(lines,name)) {
        if (!safe(name) || ++count > 100000U) throw std::runtime_error("Invalid project entry");
        const std::filesystem::path relative(name);
        const auto packaged = "project/" + name;
        AAsset* asset = AAssetManager_open(app->activity->assetManager,packaged.c_str(),AASSET_MODE_STREAMING);
        if (!asset) throw std::runtime_error("Project entry missing: " + name);
        const auto bytes = AAsset_getLength64(asset);
        if (bytes < 0 || bytes > 512LL*1024*1024 || total+static_cast<std::uint64_t>(bytes) > 1024ULL*1024*1024) {
            AAsset_close(asset); throw std::runtime_error("Project extraction budget exceeded");
        }
        total += static_cast<std::uint64_t>(bytes);
        std::filesystem::create_directories((stage/relative).parent_path());
        std::ofstream output(stage/relative,std::ios::binary);
        std::array<char,65536> buffer{};
        std::int64_t copied = 0;
        int chunk = 0;
        while ((chunk = AAsset_read(asset,buffer.data(),buffer.size())) > 0) {
            output.write(buffer.data(),chunk); copied += chunk;
        }
        AAsset_close(asset);
        output.close();
        if (chunk < 0 || copied != bytes || !output) throw std::runtime_error("Project extraction failed");
    }
    if (!std::filesystem::is_regular_file(stage/manifest) || !std::filesystem::is_regular_file(stage/"cooked.json"))
        throw std::runtime_error("Cooked project metadata missing");
    std::filesystem::remove("installed-project.sha256");
    const std::filesystem::path backup = "cooked-project-previous";
    if (std::filesystem::exists(installed)) {
        std::filesystem::remove_all(backup);
        std::filesystem::rename(installed, backup);
    }
    try {
        std::filesystem::rename(stage, installed);
    } catch (const std::filesystem::filesystem_error&) {
        if (std::filesystem::exists(backup)) std::filesystem::rename(backup, installed);
        throw;
    }
    std::filesystem::remove_all(backup);
    if (!revision.empty()) std::ofstream("installed-project.sha256") << revision;
    cookedProject = std::filesystem::absolute(std::filesystem::path("cooked-project")/manifest);
}
void CopyPlugins(android_app* app) {
    const std::filesystem::path root = app->activity->internalDataPath;
    const std::filesystem::path destination = root / "Plugins";
    AAsset* index = AAssetManager_open(app->activity->assetManager, "plugins-files.txt", AASSET_MODE_BUFFER);
    if (index == nullptr) {
        // Remove plugins left by an older APK so an upgrade cannot keep loading stale binaries.
        std::filesystem::remove_all(destination);
        return; // A runtime without bundled engine plugins is valid.
    }
    const auto length = AAsset_getLength64(index);
    if (length < 1 || length > 1024 * 1024) {
        AAsset_close(index);
        throw std::runtime_error("Invalid Android plugin index");
    }
    std::string names(static_cast<std::size_t>(length), '\0');
    const auto read = AAsset_read(index, names.data(), names.size());
    AAsset_close(index);
    if (read != length) throw std::runtime_error("Truncated Android plugin index");

    const auto safe = [](const std::filesystem::path& path) {
        if (path.empty() || path.is_absolute() || path.lexically_normal() != path) return false;
        for (const auto& part : path) if (part == ".." || part == ".") return false;
        return true;
    };
    const std::filesystem::path stage = root / "Plugins.extracting";
    const std::filesystem::path backup = root / "Plugins.previous";
    std::filesystem::remove_all(stage);
    std::filesystem::create_directories(stage);

    std::uint64_t total = 0U;
    std::size_t count = 0U;
    try {
        std::istringstream lines(names);
        std::string name;
        while (std::getline(lines, name)) {
            if (!safe(name) || ++count > 2048U) throw std::runtime_error("Invalid Android plugin path");
            const std::filesystem::path relative(name);
            const std::string packaged = "Plugins/" + name;
            AAsset* asset = AAssetManager_open(app->activity->assetManager, packaged.c_str(), AASSET_MODE_STREAMING);
            if (asset == nullptr) throw std::runtime_error("Android plugin asset missing: " + name);
            const auto bytes = AAsset_getLength64(asset);
            if (bytes < 0 || bytes > 512LL * 1024 * 1024 ||
                total + static_cast<std::uint64_t>(bytes) > 1024ULL * 1024 * 1024) {
                AAsset_close(asset);
                throw std::runtime_error("Android plugin extraction budget exceeded");
            }
            total += static_cast<std::uint64_t>(bytes);
            const std::filesystem::path outputPath = stage / relative;
            std::filesystem::create_directories(outputPath.parent_path());
            std::ofstream output(outputPath, std::ios::binary | std::ios::trunc);
            std::array<char, 65536> buffer{};
            std::int64_t copied = 0;
            int chunk = 0;
            while ((chunk = AAsset_read(asset, buffer.data(), buffer.size())) > 0) {
                output.write(buffer.data(), chunk);
                copied += chunk;
            }
            AAsset_close(asset);
            if (chunk < 0 || copied != bytes || !output) {
                throw std::runtime_error("Android plugin extraction failed: " + name);
            }
            if (outputPath.extension() == ".so" && ::chmod(outputPath.c_str(), 0555) != 0) {
                throw std::runtime_error("Could not make Android plugin library read-only: " + name);
            }
        }
        std::filesystem::remove_all(backup);
        if (std::filesystem::exists(destination)) std::filesystem::rename(destination, backup);
        std::filesystem::rename(stage, destination);
        std::filesystem::remove_all(backup);
    } catch (...) {
        std::filesystem::remove_all(stage);
        if (!std::filesystem::exists(destination) && std::filesystem::exists(backup)) {
            std::filesystem::rename(backup, destination);
        }
        throw;
    }
}
void CopyShaders(android_app* app) {
    const std::filesystem::path directory = std::filesystem::path(app->activity->internalDataPath) / "shaders";
    std::filesystem::create_directories(directory);
    AAssetDir* assets = AAssetManager_openDir(app->activity->assetManager, "shaders");
    if (assets == nullptr) throw std::runtime_error("Shader asset directory missing");
    while (const char* name = AAssetDir_getNextFileName(assets)) {
        const std::string path = std::string("shaders/") + name;
        AAsset* asset = AAssetManager_open(app->activity->assetManager, path.c_str(), AASSET_MODE_BUFFER);
        if (asset == nullptr) { AAssetDir_close(assets); throw std::runtime_error("Shader asset missing"); }
        if (AAsset_getLength(asset) > 0 && AAsset_getBuffer(asset) == nullptr) {
            AAsset_close(asset); AAssetDir_close(assets);
            throw std::runtime_error("Shader asset mapping failed");
        }
        std::ofstream output(directory / name, std::ios::binary);
        output.write(static_cast<const char*>(AAsset_getBuffer(asset)), AAsset_getLength(asset));
        AAsset_close(asset);
        if (!output) { AAssetDir_close(assets); throw std::runtime_error("Shader extraction failed"); }
    }
    AAssetDir_close(assets);
    std::filesystem::current_path(app->activity->internalDataPath);
}
}
extern "C" void android_main(android_app* app) {
    Host host; host.app = app;
    app->userData = &host; app->onAppCmd = Command; app->onInputEvent = Input;
    try { CopyShaders(app); CopyPlugins(app); ExtractProject(app); }
    catch (const std::exception& error) {
        __android_log_print(ANDROID_LOG_ERROR, "AfterlightEngine", "Assets failed: %s", error.what());
        host.Fail(error.what());
    }
    while (app->destroyRequested == 0) {
        const bool active = host.engine && host.resumed && app->window != nullptr;
        for (int dispatched = 0; dispatched < 16 && !app->destroyRequested; ++dispatched) {
            android_poll_source* source = nullptr;
            const int timeout = !active && dispatched == 0 ? -1 : 0;
            if (ALooper_pollOnce(timeout, nullptr, nullptr, reinterpret_cast<void**>(&source)) < 0) break;
            if (source != nullptr) source->process(app, source);
        }
        if (app->destroyRequested != 0) break;
        if (host.engine && host.resumed && app->window != nullptr) {
            try {
                host.engine->TickFrame(); host.UpdateDemo();
                if (!host.engine->GetServices().GetWindowManager().IsValid()) {
                    __android_log_print(ANDROID_LOG_ERROR, "AfterlightEngine", "EGL context lost; restarting runtime");
                    host.RecoverGraphics();
                }
            }
            catch (const std::exception& error) {
                __android_log_print(ANDROID_LOG_ERROR, "AfterlightEngine", "Frame failed: %s", error.what());
                host.Stop(); host.Fail(error.what());
            }
        }
    }
    host.Stop();
}
