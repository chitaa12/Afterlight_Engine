# Engine/PluginSDK - plugin host and SDK

How a plugin, in this repository or outside it, reaches the engine: through one C ABI, never through engine headers.

## Layers

| Where | What |
|---|---|
| `Engine/PluginSDK/Expose/ae_*.h` | The SDK. Plain C headers, no engine includes (a test keeps it so). A plugin built outside this repository vendors these files and nothing else of the folder. |
| `Engine/PluginSDK/` (the rest: `Expose/`, `Internal/`, `Tests/`) | The host. Loads a plugin library, checks its manifest and capabilities, gives it an `AeHost` table, keeps the engine's service registry, and cleans up after it on unload. Engine-only: never vendored. |
| `Engine/Plugins/` | The plugins themselves, one folder each (`Animation/PoseDrive`). |
| Engine modules (runtime, editor) | Implement the service tables (assets, windows, widgets, graph nodes, viewport, project data) and register them with the host at startup. |
| The plugin | One shared library per platform that exports `AeNativePluginEntry`. |

A plugin includes `ae_plugin_abi.h` and the service headers it uses. It never includes an engine header, never links an engine library and never sees a C++ type of the engine.

## ABI rules

- Plain C: fixed-width integers, pointers, structs of function pointers. No exceptions, no standard-library types across the boundary.
- Every struct starts with its own size (or an `AeServiceHeader`). Either side grows a struct by appending fields; a reader checks `structSize` before it touches a field added later.
- A service id carries its major version (`ae.assets.v1`). A breaking change is a new id (`ae.assets.v2`); the engine may offer both.
- What a plugin may find is decided by the capabilities its descriptor declares. A service names the capability it needs; `getService` returns null and logs which one was missing.
- The plugin's resources (windows, asset types, widgets, graph nodes) are owned by the host per plugin. `AeHost::onUnload` and the engine's own cleanups run after `shutdown`, last added first, while the library is still mapped, so an unload leaves nothing of the plugin behind.
- Threading: the host is called from the thread that called `initialize` (the editor's UI thread) unless a function says otherwise. `log`, `allocate`, `deallocate`, `monotonicTimeNs` are safe from any thread.
- Platforms that cannot load a library at run time (iOS, consoles) link the plugin in and register its descriptor through the same entry; the ABI is the same.

## Services

1. **Core** (done): `AeHost` with log, memory, time, `getService`, `onUnload`; descriptor ABI 3; per-plugin context with capability checks and cleanups; the engine's service registry.
2. **ae.assets.v1** (done, editor): register an asset type (extension, label, Add-menu group, create, open) and write the files of the plugin's own types (`writeAssetFile`; a write to any other extension is `AE_ERR_DENIED`).
   **ae.project.v1** (done, runtime: editor and game): the project's content root, its files with their GUIDs, an asset's file from its GUID, and the payload of an `.ae*` file by kind (`copyContentRoot`, `listFiles`, `resolveGuid`, `readAssetFile`). Capability `ae.project.read`; the engine binds it to its file index and asset database before plugins load.
   **ae.character.v1** (done, runtime): act on a character by its entity id: `isCharacter`, `pose` / `setPose` (position and yaw; unparented characters only), `playClip` / `releaseClip` / `clipState` (the host plays a clip on the character over its graph, even a bare one, with fade in and out). Capability `ae.character.control`.

   **ae.ragdoll.v1** (done, runtime): `hasRagdoll`, `activate` (limp or powered, with an extra velocity), `recover`, `release`, `state` for a character's ragdoll (the Ragdoll3D on it or below it). Capability `ae.ragdoll.control`.

   **ae.update.v1** (done, runtime): `registerUpdate` / `unregisterUpdate`, a per-frame callback with the simulated delta while the game runs; at most 32 per plugin. Capability `ae.runtime.update`.

   **ae.commands.v1** (done, runtime): `registerCommand` / `unregisterCommand`, named JSON-in JSON-out commands (`plugin.command`) the game calls through `PluginRuntime::InvokePluginCommand`. Capability `ae.runtime.commands`. Scripts and blueprints reach them with `plugin.call(name, json)` and the Plugins nodes (Call Plugin Command, Answer Int/Float/Text).

   **ae.physics.v1** (done, runtime: editor play and game): read-only questions to the world's colliders: `raycast`, `sphereCast`, `capsuleCast` (origin, direction, distance, layer mask in; entity, point, normal, distance and flags out; `AE_PHYSICS_HIT_CONSERVATIVE` and `AE_PHYSICS_HIT_STARTED_INSIDE`). Bad input (non-finite, zero direction, negative distance or radius) and no world answer "nothing". Capability `ae.physics.query`; the engine binds it to its entity manager and raycast system before plugins load. Accuracy is the engine's own (sphere casts exact against sphere and capsule colliders, capsule casts conservative).
3. **ae.ui.v1** (done): retained widgets by handle (boxes, panel, splitters, scroll, stack, label, buttons, text input, check box, combo, slider, progress, segmented, table), menus, search menus and dialogs, with callbacks drawn by the engine's UI so a plugin looks like the editor.
4. **ae.windows.v1** (done): open an OS window (title bar, menus, toolbar, document tab, dirty mark), add a slot and tabs to an entity editor, add an entry to the menu bar.
5. **ae.graph.v1** (done, runtime): register an animation graph node type (settings, validate, step).
6. **ae.viewport.v1 / ae.animation.v1** (done): a studio preview view (bones), animation clips read only (rest pose, sampling).
7. **PoseDrive** is a real plugin library on the SDK (`Plugins/Animation/PoseDrive`): its runtime core, its graph node and its editor (asset type, windows, entity tab) use these services and nothing of the engine's internals.

## The C++ wrapper

`ae_plugin.hpp` (header only, on top of the C headers) wraps the services in small classes: `ae::Widget`, `ae::Table`, menus and dialogs, `ae::Window`, `ae::EntitySession`, `ae::RegisterAssetType`, `ae::Raycast` / `ae::SphereCast` / `ae::CapsuleCast` (ae.physics), `ae::PlayCharacterClip` / `ae::SetCharacterPose` and the other character calls, `ae::RegisterUpdate`, `ae::RegisterCommand`, `ae::ContentRoot` / `ae::ListFiles` / `ae::ResolveGuid` / `ae::ReadAssetFile` (ae.project) and `ae::WriteAssetFile` (ae.assets), `ae::View`, `ae::Clip`, `ae::RegisterGraphNodeType`, and `AE_DEFINE_PLUGIN`. A plugin written with it still crosses the boundary with plain C only.

## Capabilities

`ae.editor.assets`, `ae.editor.ui`, `ae.editor.windows`, `ae.runtime.graph`, `ae.runtime.animation`, `ae.editor.viewport`, `ae.project.read`, `ae.physics.query`, `ae.character.control`, `ae.runtime.update`, `ae.runtime.commands`, `ae.ragdoll.control`. A plugin declares what it needs in its descriptor; the editor's plugin window shows them.

## The host's files

One module, shared by the runtime and the editor; it sits beside `Runtime/` and `Editor/`:

| File | What it is |
|---|---|
| `native_plugin_host.{h,cpp}` | Loads a native plugin (a shared library with the `AeNativePluginEntry` C entry point) and calls its initialize / shutdown. |
| `plugin_host_context.{h,cpp}` | The `AeHost` table made for one loaded plugin: its capabilities, the services it may find, and the cleanups that run when it unloads. |
| `plugin_service_registry.{h,cpp}` | The engine's services by id (`ae.assets.v1`), each with the capability it needs. |
| `plugin_manager.{h,cpp}` | Finds `.plugin` folders, keeps which plugins are on, and loads the enabled ones. |
| `plugin_registry.{h,cpp}` | Manifest registry and registration scopes for native plugins. |
| `plugin_manifest_validation.{h,cpp}` | ABI negotiation and capability policy checks for native plugin manifests. |
| `blueprint_plugin_api.{h,cpp}` | Blueprint extensions: API versioning, `IBlueprintPluginExtension`, `.plugin` manifests, dependency-ordered loading and custom node registration. |

`Tests/` holds the tests; `Tests/Fixtures/` the test plugin libraries built by `aebt.py`.
