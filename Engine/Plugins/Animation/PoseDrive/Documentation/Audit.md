# PoseDrive: audit of the Afterlight repository (planning only, no implementation)

Copyright (c) 2026 Westward Studio. Status: DRAFT for review. Nothing in this folder is built; no engine file was changed.
Audit baseline: `master` at `20fc0b1`. Everything below was read from source; nothing was compiled or run yet (section 8 lists what is unverified).

---

## 1. Architecture assessment

### 1.1 Facts that shape the design

| # | Finding | Evidence | Consequence |
|---|---|---|---|
| F1 | There are **two graph models and they DO have converters** (the comment at the top of `pose_graph.h` saying "Nothing converts between them yet" is stale). | `Runtime/Objects/Animation/Expose/animation_pose_bridge.h` has `ConvertCorePoseGraphToAnimationGraph`, `ConvertCoreStateMachineToAnimationGraph`, `ConvertAnimationGraphToCorePoseGraph`. | The authored `AnimationGraphComponent` is canonical. PoseDrive nodes extend it; no new converter family is needed, only extension of the existing bridge. |
| F2 | The authored graph already has 19 node kinds: Clip, Blend2, BlendSpace1D/2D, Additive, OneShot, TimeScale, StateMachine, Select, LayeredBlend, TimeSeek, Slot (montage), TwoBoneIK, ModifyBone, LookAt, BlendByBool, SavePose/UsePose. Evaluation (`StepSkeletalAnimationGraph`) already does root motion, inertialization, crossfade and event firing. | `animation_graph_component.h`, `animation_graph.h` | Pose Blend, Output Pose, State Machine, Blend, Conditional (BlendByBool/Select), IK and Pose Cache (SavePose/UsePose) **exist**. PoseDrive must not rebuild them. |
| F3 | `AnimationGraphNodeKind` is a closed `uint8_t` enum, max 256 nodes per graph. A native plugin cannot add enum values. | same | PoseDrive nodes need ONE generic engine node kind ("external node": plugin node id + typed parameter bag + inputs) evaluated through a plugin-registered service. That is a small, general engine seam, not a PoseDrive special case. |
| F4 | Native plugin ABI v2 gives a plugin only: `logMessage`, `allocate/deallocate`, `registerService/findService`, `monotonicTimeNs`. | `Plugins/Expose/native_plugin_host.h` | The service table (`registerService/findService`) is the intended extension mechanism. The engine must publish services (physics queries, graph-node host, editor panel host, asset access); PoseDrive publishes services (graph node evaluators, database access). No ABI bump needed. |
| F5 | `EditorPanelExtension` is only `{panelId, title}`. There is no draw callback, no PRISM hand-off. `EditorExtensionRegistry` is a plain registry. | `Editor/EditorCore/Expose/editor_tooling_services.h` | A plugin cannot yet put a working panel on screen. The editor needs a real panel-host seam (see 3, "Missing systems"). The existing graph editor (`EditorAnimGraphPanel`) is an editor-internal class, a `friend` of `Editor`; a plugin cannot link into it. |
| F6 | Runtime plugin discovery is **one level**: `<enginePluginsDirectory>/<name>/<name>.plugin` + a shared library per platform. `category` ("Animation") already groups plugins in the Plugins window. | `plugin_manager.h`, `engine_core.cpp:1240` | The **deployed** layout is `Plugins/PoseDrive/<name>.plugin`. The **source** tree can be `Engine/Plugins/Animation/PoseDrive/` (category folder) if packaging flattens it. |
| F7 | **Build hazard:** AEBT assigns to a module every `.cpp` under its directory (excluding `Tests`) and every `Expose`/`Internal` folder found by `rglob`. `Engine/Plugins` is the `Plugins` module; `Engine/Runtime/Animation` is the `Animation` module. | `Tools/AEBT/aebt.py` lines ~311-345 | Placing PoseDrive under either directory makes the parent module **swallow all PoseDrive sources and include paths**. AEBT needs a rule: a directory holding its own `*.Build.cs` is a separate module and is pruned from its parent's walk. Needs a test in `Tools/test_aebt.py`. |
| F8 | Rust: one `no_std` static lib (`ae_rust`), plain C ABI, `panic=abort`, vendored deps only, "safety, not speed". C++ owns every buffer; status-code returns. | `Engine/Rust/README.md`, `CONTRIBUTING.md` 2b | Decision made: separate crate. It keeps the C-ABI rules (plain data, C++-owned buffers, status codes, abi version, vendored deps) and may use `std`. |
| F9 | The engine has ONE humanoid skeleton (162 bones, A-pose, metres, +Y up, +Z forward) and "conforming" retargets models/clips onto it. `AnimationClipAsset` carries a `conformed` flag, rest skeleton, root-motion-capable bone tracks and events. | `Runtime/Retarget/README.md`, `Runtime/Asset/Expose/animation_clip_asset.h` | Humanoid-only (confirmed by you) is cheap: feature extraction can use bone *roles* resolved from the humanoid's names via Retarget, not per-clip name mappings. Reject non-conformed clips at database build. |
| F10 | Physics gives raycast, sphere/box/capsule cast, `CharacterController`, `CharacterWorldQuery`. Box/unknown targets are **conservative world AABBs**, not exact oriented shapes. Navigation's bake already measures slope, headroom and ground by raycasts. | `shape_cast_system.h`, `character_world_query.h`, `Navigation/README.md` | Environment analysis = a probe layer over `IRaycastSystem`/cast APIs (reuse). Rotated obstacles will be measured conservatively; that limit must be documented and tested, not hidden. |
| F11 | Engine has `Threading` and `Scheduling` modules under `Runtime/Core`. | directory listing | Rust-owned threads next to the engine scheduler risks oversubscription. Open design question (section 8). |
| F12 | Tests are GoogleTest in `AETests`, wired by `Engine/Tests/CoreTests.Build.cs` (`ExtraSourceDirectories`, module list). Plugin fixture libs are compiled by a hardcoded block in `aebt.py` (~line 640). `Tools/performance/` has frame report and process measurement scripts. | files above | PoseDrive tests join `AETests`; benchmarks reuse `Tools/performance`. A real plugin library build needs an AEBT target for plugin shared libs (today only fixtures are built, with raw `g++`). |
| F13 | `editor_plugins_window_tests.cpp` already uses a fixture named "Motion Matching" (`ae.motion`, category Animation). There is no motion-matching code in the repo. | grep over repo | No existing implementation to reuse or conflict with. Grep for pose search, motion matching, vault, mantle, traversal, ledge, takedown, climb found nothing animation-related (only unrelated asset/IK hits). |

### 1.2 Target architecture

```
Engine/Plugins/Animation/PoseDrive/           (source tree; deployed as Plugins/PoseDrive/)
  <name>.plugin                                  id "ae.posedrive", category "Animation"
  PoseDrive.Build.cs                           shared-library module (own AEBT module, pruned from "Plugins")
  Source/Runtime/...  Source/Editor/...        as in the brief, adapted
  Rust/posedrive_core/                         separate std crate, C ABI, zero fetched deps
  Tests/  Benchmarks/  Documentation/
```

Layers (arrows are "may depend on"):

```
Editors/Viewports (PRISM) -> Runtime services <- Graph node evaluators -> Engine graph seam
Runtime services -> { Rust core (batch FFI) , Physics query service , Asset service }
Rust core -> nothing (pure data in, pure data out)
```

Principles: (1) PoseDrive asks the engine, the engine does not know PoseDrive; (2) hard physical constraints are filters applied before cost ranking; (3) every selection returns an explanation (accept/reject reason per candidate); (4) one batched FFI call per character per frame in the steady state; (5) the database schema (which features, which weights, which bone roles, which tags) is a data asset, never code.

---

## 2. Existing-systems reuse plan

| Need | Reuse | Do not build |
|---|---|---|
| Clip data, events, root motion | `AnimationClipAsset`, `.aeanim` v3 | A second clip format (only a *cooked search database* derived from clips) |
| Skeleton / bone roles | Retarget humanoid + conforming | Name-mapping tables |
| Pose output, blends, IK, layers, slots, inertialization | `StepSkeletalAnimationGraph`, `TwoBoneIK`, `LookAt`, `LayeredBlend`, `Slot`/montage, `SavePose`/`UsePose` | Pose blend/cache/IK nodes |
| State machine, blend spaces | `StateMachine`, `BlendSpace1D/2D` nodes + editor views | A new state machine |
| Graph authoring | `AnimationGraphComponent` + `EditorAnimGraphPanel` (extend with the generic external-node kind) | A separate graph editor |
| Ground, obstacle, clearance, landing probes | `IRaycastSystem`, sphere/box/capsule cast, `CharacterWorldQuery`, `CharacterController` | A private collision world |
| Slope/headroom/walkability concepts | Navigation bake logic; navmesh/paths for Path Following | A second walkability model |
| Gameplay inputs and capabilities | `Pawn`, `GameplayAttributes`, `GameplayTags`, `AbilitySystem`, `interact_requested_event` | Custom capability containers (capabilities are tags + attributes) |
| Ragdoll on interrupted takedown | `ragdoll_solver`, `ragdoll_world` | A second ragdoll |
| UI | PRISM (`Docking`, `Views`, `CurveEditor`, `Gizmo`, `EngineView`, `Profiler`), `Editor/Viewport` (orbit camera, grid, gizmo/bone overlays, studio backdrop used by Montage/Retarget previews) | Any new UI framework |
| Loading/thumbnails | `editor_loading_manager` (shared async loading) | Own loader UI |
| Distribution | Plugin manager/registry/manifest policy, `Pack` | Own loader |
| Profiling | `prism/Profiler.h`, `Tools/performance` | Own profiler |

---

## 3. Missing systems (everything PoseDrive needs that does not exist)

Engine-side seams (small, general, each with tests; these are the only engine changes, all directly in service of PoseDrive):
- **S1** AEBT: nested-module pruning + plugin shared-library target (F7, F12).
- **S2** Graph "external node" kind + service interface for evaluation, validation and editor description (F3).
- **S3** Editor panel host for plugins: extend `EditorPanelExtension` with a PRISM build/draw/tick contract and a viewport surface (F5).
- **S4** Engine-published services for plugins: physics queries, asset resolve/stream, time/animation state (F4).
- **S5** Packaging flatten rule `Animation/PoseDrive` -> `Plugins/PoseDrive` (F6).

PoseDrive-side: schema asset, database builder/annotator/validator, cooked DB format + loader, Rust core (features, indexes, search kernels, trajectory and environment analysis), search cache, async job layer, movement selector, trajectory predictor/evaluator/corrector, environment analyzer + capability model, traversal solver + clip capability annotation, interaction/takedown databases + synchronizer, graph node evaluators, nine editors and viewports, debug/explain/record-replay, tests, benchmarks.

---

## 4. Implementation roadmap (small, complete phases; each ships code + tests + integration validation + no stubs)

| Phase | Content | Exit criteria |
|---|---|---|
| 0 | S1 (AEBT nested modules, plugin lib target) + PoseDrive plugin skeleton that really loads, registers a service, and unloads cleanly | New AEBT tests; plugin load test in `AETests`; engine suite unchanged |
| 1 | Schema asset + feature extraction + cooked DB format + builder + validator (Rust core, batch FFI, C++ loader) | Round-trip and corruption tests; build of a 10k/100k/1M synthetic DB timed |
| 2 | Search: linear SIMD (AVX2/SSE/NEON + scalar), KD-tree, VP-tree, other candidates; benchmark-driven choice; result cache; incremental update; async build | Written benchmark report picks the algorithm; equivalence tests across implementations |
| 3 | S2 + Pose Database/Pose Search/Evaluation/Cache nodes; Pose Database + Pose Search editors; character preview viewport (needs S3) | Graph runs a database-driven character in a headless test and in the editor |
| 3b | Pose Database editor (asset editor opened from the level editor's asset table, same layout language and asset logo as the level/entity editors, with a refined UX): viewport + preview, clips and tags panel, schema/channels panel with build and progress, search/debug panel, and an animation-library slot that supplies the clips the database is built from. Inside the entity editor the database is chosen in a slot beside the entity name (e.g. Player) and opening it goes to the same editor; placement to be confirmed from the user's reference picture. Needs S3 (preview viewport). | Open, edit, build and preview a database from both entry points; editor tests; no regression |
| 4 | Movement system + Movement Editor; Locomotion/Speed/Direction/State nodes; trajectory prediction/evaluation/correction/path-follow + Trajectory Editor | All 15 movement categories selected from data; no clip names in code |
| 4b | Pose Router: a table asset that picks which pose database (or clip set) the Pose Search node searches, from the character's state (stance, gait, direction, movement mode, any graph value); Router Editor (section 18) | Router picks the same database as the equivalent hand-written categories in tests; every row of a table is reachable or reported; no state names in code |
| 5 | Environment analysis (S4 physics service) + capability model + Environment Analysis Editor | Probe accuracy tests incl. rotated and sloped geometry, documented AABB limits |
| 6 | Traversal (vault/mantle/ledge/climb/wall/crawl/slide/gap/step/tight-space) + clip capability annotation + Traversal Editor | Feasibility filter rejects every infeasible candidate in a scenario corpus |
| 7 | Interaction (anchors, position/orientation/contact matching, paired clips) + Interaction Editor. **Back in scope (2026-12-06), planned in section 20.** | Paired selection tests |
| 8 | Takedown (front/rear/side, sync, interruption, exit, ragdoll handoff) + Takedown Editor. **Back in scope (2026-12-06), planned in section 20.** | Sync and interruption tests |
| 9 | Remaining graph nodes (trajectory/environment/traversal/interaction/control families), graph debugging, record/replay | Full node catalogue evaluated in integration tests |
| 10 | Hardening: CI benchmark gates, fuzzing of DB loader/FFI, documentation, platform pass (Windows/Linux/Android) | All three platforms green, gates enforced |

Order note: editors are built inside the phase of the system they edit, so every phase is demonstrable. Phase 0 and the seams (S2-S4) are the largest risk and go first.

---

## 5. Dependency map

```
P0 plugin+AEBT ─┬─> P1 DB/features ──> P2 search ──> P3 graph nodes + panel host ──┬─> P4 movement/trajectory
                │                                                                  ├─> P5 environment ──> P6 traversal
                └─> S3/S4 seams (needed by P3, P5) ───────────────────────────────>└─> P7 interaction ──> P8 takedown
P4,P6,P8 ──> P9 remaining nodes/debug ──> P10 hardening
```
External engine dependencies: Animation, Objects/Animation (graph), Asset, Retarget, Physics, Navigation (path follow), Gameplay, Scene/Component, Plugins, Prism, EditorCore, Editor/Viewport, RustBridge (conventions only), Scheduling/Threading (undecided), Pack, Tools/AEBT.

---

## 6. Testing strategy

- GoogleTest in the plugin's `Tests/`, added to `AETests` through `ExtraSourceDirectories`; Rust unit and property tests in the crate (`cargo test`).
- Per CONTRIBUTING 3: default, degenerate (NaN/inf, null, empty, out of range), capacity saturation, stale-handle cases for each module.
- Determinism: same input -> byte-identical results across scalar/AVX2/NEON paths and across thread counts.
- Equivalence: every index (KD, VP, SIMD linear) is checked against brute-force ground truth on random and adversarial data.
- Scenario corpus: obstacle layouts (heights, widths, depths, slopes, tight spaces, missing landing) with expected accept/reject reason codes, run headless.
- Integration: graph with PoseDrive nodes evaluated through `StepSkeletalAnimationGraph`; plugin load/unload; editor panel tests in the existing editor test style (including PRISM golden tests where a visual contract exists).
- Fuzzing: cooked DB loader and FFI entry points (Rust `cargo fuzz` or equivalent, verify available toolchain first).
- Regression guard: existing `AETests` and `AEPrismTests` must stay green before/after every phase.

## 7. Performance strategy

Targets below are **hypotheses to be measured, not claims.**
- Measure first: a harness (Benchmarks/) producing P50/P95/P99 search latency, throughput of candidate evaluation, DB load time, memory, FFI overhead (per-call vs batched), parallel scaling, and frame-time impact through `Tools/performance`.
- Data sizes: 10k / 100k / 1M samples; larger (e.g. 4M) if RAM allows. Rough memory model: samples x feature dimension x bytes; at 32 dims, 1M samples = 128 MB (f32), 64 MB (f16), 32 MB (u8). Mobile will need quantization and fewer dims; the schema must express per-platform feature sets.
- Techniques to evaluate, keep only what measures better: SoA aligned layout; quantized features; coarse pruning then SIMD refine; temporal coherence (search near the current index first, full search on a miss); hard-constraint filtering before expensive trajectory/environment evaluation; zero allocation on the hot path; one batched FFI call per character per frame; LOD of search rate by distance/importance.
- Index choice (KD, VP, linear SIMD, plus candidates such as a bounding-box-pruned blocked scan or product quantization) is decided by the benchmark report; curse of dimensionality makes a KD-tree a likely loser at 30+ dims, but that is a hypothesis.
- CI gate: regression threshold on P99 and memory per benchmark; results published as artifacts.

---

## 8. Integration risks and unverified items

Risks: (R1) AEBT change touches shared build tooling, so it needs its own tests and a check that every existing module still resolves identically. (R2) The external graph node kind changes serialization of authored graphs; needs versioning and a load test with old assets. (R3) Editor panel-host seam touches `EditorCore`; keep it additive. (R4) Rust threads vs engine scheduler. (R5) Physics AABB conservatism limits clearance accuracy on rotated geometry. (R6) Android: NEON path, memory limits, `dlopen` plugin loading, Rust target availability. (R7) Plugin hot unload while a scope is open is blocked by design; PoseDrive must hold scopes correctly. (R8) First-person: no first-person arms rig support found in the engine; needs a decision.

Not yet verified (no build run, files only skimmed): `Scheduling`/`Threading` API; exact PRISM panel/dock lifecycle and `EngineView` hosting for an external panel; how `Pack` handles plugin libraries; Android plugin loading path; contents of `Tools/performance` workloads; the current baseline of `AETests` and `AEPrismTests` on this machine; whether Rust toolchain and targets are installed here.

## 9. Phase 3 status (runtime)

Done: seam S2 (an External graph node kind with a plugin registry; the engine plays the chosen clip, so root motion, events, conform and fades are reused) and the `posedrive.pose_search` node with its `PoseDatabaseLibrary`. The node covers the roadmap's Pose Database, Pose Search, Evaluation and Cache nodes as one data-driven node: the database is named in the node's settings, the query is built from bound graph parameters, tag filters and thresholds are settings, and `SearchCache` is the cache. Every decision has a reason code and an explanation (`Explain()`).

Exit criterion (headless): met by `PoseSearchNodeTest` (a graph with a database-driven character picks, holds and switches clips as its movement parameter changes).

Not done in this phase: the Pose Database / Pose Search editors and the preview viewport (editors deferred), and temporal-coherence search (Phase 4). A node's settings are read when its instance is created, so editing them needs the graph reloaded.

## 10. Phase 3b (planned, not started)

The Pose Database editor and its entry points. Specified from the user's reference picture (the editor's top-left: the menu bar with a document tab row under it, the first tab being "Main" with a small asset icon).

**Where it opens**
- From the level editor's asset table: a Pose Database asset opens in its own editor window (its own OS window), with the level editor's layout language and the asset's own logo.
- From inside an entity (entity editor, where the entity's Pose Database slot sits beside the entity name, e.g. Player): the database opens as another tab in the document tab row next to "Main". It is a shortcut: one click moves between the entity and its database, with no extra window.

**Tab row behaviour**
- Each tab shows the asset icon and name, and has an X to close it.
- When the tabs no longer fit, the row shows `<` and `>` scroll arrows (and a way to reach a hidden tab).
- Switching to a database tab changes the whole workspace: panels, toolbar and settings become the database editor's; switching back to "Main" restores the entity's.
- The same behaviour applies to every Pose Database opened this way, one tab per database.

**Viewport**
- A preview viewport in the database editor with a mesh floor (a ground grid, as in a typical preview scene), the preview character, playback of the selected clip, and an overlay of the query and the matched pose. Needs S3 (preview viewport). The viewport toolbar is the one the level editor already has (select/move/rotate/scale, snapping, Perspective, Lit, Preview).

**Panels**: clips + tags, schema/channels (build, progress, cancel), search/debug (query, top-k, costs, reason), and the animation-library slot that supplies the clips the database is built from.

**Exit criteria**: open, edit, build and preview a database from both entry points; tab open/close/overflow/switch behaviour covered by editor tests; no regression.

**Audit of the editor (done at the start of 3b)**
- Every asset editor already follows one pattern: a window class (`EditorAnimationLibraryWindow`, Retarget, Montage, VFX) with the shared chrome (`BuildEditorHeader`: logo box, menus, `DocumentTab`, drag strips). The entity editor is the same with a viewport (`EditorViewports::entity`), a Components tree and Details. `DocumentTab` is a single tab per window today, so the multi-tab row is new.
- The Asset Table's types (`ItemType`, its icon, label and tint switches, the Add menu, `OpenEntry`) and the content catalogue are closed engine code: a plugin cannot add an asset type or an editor yet. That is the seam S3 (see section 3): a general editor extension registry that lets a plugin register an asset type (extension, label, icon, "Add" entry, open handler) and a window, without EditorCore knowing PoseDrive.
- The asset type registry is a static table, so `.aeposedb` is a new engine `AssetKind::PoseDatabase` (like `.aefx` was).

**Slices** (each commits with tests; the exit criteria above close at 3b.6)
1. 3b.1 Asset: `.aeposedb` (`PoseDatabaseAsset`: animation library GUID, schema text, per-clip rules, quantization, index) with registry, cooker dependency check and tests. *Done.*
2. 3b.2 S3: `EditorAssetTypes()` registry in EditorCore (extension, label, Add submenu, create and open handlers) with tests; the Asset Table lists `.aeposedb` as the Pose Database type with its own icon, the +Add > Animation submenu shows the registered types beside Animation Library, and a double click or Open calls the handler. *Done (the handlers are registered by the PoseDrive editor in 3b.3, so the menu entry appears with it).*
3. 3b.3 PoseDrive editor module: the window and panels (clips + tags, schema/channels, build with progress and cancel, animation-library slot), registered only while the plugin is on. *Done* except the search/debug panel (needs the preview, 3b.4); checked by 4 registration tests and by running the editor under a virtual display (screenshots in `Screenshots/`: the +Add > Animation entry, the asset table entry, the window, the Add Channel dialog). Clip rows, a real build and tag editing were not exercised in that run (the test project has no animation library).
4. 3b.4 Preview viewport with the ground mesh floor, preview character, clip playback and the query/match overlay. *Partly done:* studio viewport (sky, floor) with the picked clip's skeleton played in place, play/pause, scrubber, joints the schema reads in the accent colour, new layout (clips and details left, preview centre, Channels and Statistics tabs below); checked in the running editor on a generated demo project (`PoseDriveDemoContent` test, `AE_POSEDRIVE_DEMO_DIR`) including a real build (42 poses, 30 dimensions). *Not done:* the search/debug tab, ghost poses of the best matches, a character mesh (the preview is a skeleton).
5. 3b.5 Multi-tab document row (X, `<` `>` overflow, switch swaps the workspace) and the entity editor's database slot beside the entity name; opening it adds the tab.
6. 3b.6 Screenshots of both entry points and the Add menu entry beside Animation; regression run.

Open questions to settle as the slices land: how the entity's database slot is stored and serialized (audited against the entity editor's inspector code in 3b.5). 3b.1 to 3b.3 are implemented. The built `.pddb` is written beside the asset; cooking it and loading it at runtime are not done yet.

**H7 (2026-12-05): PoseDrive is a plugin library.** The editor moved out of the engine: `Modules/Editor` is gone and the editor lives in the plugin (`Modules/Library`, on `ae_plugin.hpp`). The Pose Database document (`PoseDatabaseDocument`, in `Modules/Runtime`) is engine-free and reads and writes `.aeposedb` / `.aeanimlib` through `DocumentIo` (the plugin fills it from `ae.assets`: `readAssetFile`, `writeAssetFile`, `resolveGuid`, and clips through `ae.animation`). The window, the entity tab, the asset type, the channel and tag dialogs, the preview (`ae.viewport`) and builds work in the running editor (screenshots `Screenshots/h7-*.png`: window with the preview and a real build, close dialog, entity tab beside the entity). Differences from the old in-engine window: the clips table has no check-box cells (the On and Loop columns are text, toggled with the Search on/off and Loop on/off buttons or the context menu), and the property grid is rows of a label and a field. Tests: `PoseDriveEditorPlugin` loads the real library with the editor's services; the document tests run on `DocumentIo`.

**3c (2026-12-05): the game loads built databases.** The runtime has a new service, `ae.project.v1` (`PluginRuntime`; capability `ae.project.read`): content root, project files with GUIDs, GUID to file, `.ae*` payload by kind. It moved out of `ae.assets` (editor only), so a shipped game finds assets the same way the editor does. A database the editor builds names each clip `<name>@<guid>` (`MakeBuiltClipId`), so the `.pddb` itself says which asset each clip is; the plugin's loader (`posedrive_runtime_databases`) scans the project's `.aeposedb` files, loads the `.pddb` beside each under the id the asset names, binds each clip id to its guid and puts it in the library the Pose Search node searches. Databases load at plugin start, when a node asks for one that is missing (rescan at most once a second), and right after a build in the editor; a changed `.pddb` replaces the old one, a deleted one is dropped. A database built before this change has plain clip ids and is refused with a warning ("build it again"). Test: `PoseDriveRuntimeLoading` (project with clips, library and a built database; the node plays a clip by its guid), `PluginProjectService`.

**3b Search tab and ghost poses (2026-12-05).** The Pose Database editor's bottom tabs are Channels, Statistics and Search. Search takes the built database's own row nearest the previewed pose (same clip, same time), asks `SearchPoseDatabase` for the closest rows in the database's space, leaves out the query's own neighbourhood (0.2 s of its clip) and lists up to 8 matches (clip, time, cost). The matches stand beside the preview as ghost skeletons (grey; the picked row green) in the same view. It needs a database built with this version (clip ids carry the asset guid). Screenshot: `Screenshots/3b-search-ghosts.png`. Each ghost also draws its root path half a second either side of the matched pose (yellow; green for the picked one). Left of 3b: a character mesh instead of bones.

## 11. Phase 4 (movement and trajectory), slice P4.1 (2026-12-05)

Audit: the Pose Search node already searches a database's trajectory channels (`TrajectoryPosition`, `TrajectoryFacing`), but only from graph parameters a game fills with a path it computed itself (`bind.<channel>`, one Vector3 per offset). Nothing in the plugin turns "what the player asks for" into that path. The text of the roadmap's movement categories is not in the repository, so P4 starts with the one piece every locomotion needs whatever its categories are.

**P4.1 Trajectory prediction.** `posedrive_trajectory.h` (engine-free): `PredictTrajectory(TrajectoryInput, seconds)` gives the planar root position and facing at a time offset, in the character's current frame. The model: the velocity closes on the wanted velocity by half of what is left every `halflife` seconds (closed forms: `v(t) = wanted + (current - wanted)·2^(-t/h)`, position is its exact integral), and the facing turns toward the wanted facing the same way (the wanted velocity's direction when no facing is asked). A time before now is the current velocity backwards; zero halflife is the wanted velocity at once; non-finite input is a character standing still.

Node settings (all optional, the node's settings doc lists them): `predict.velocity` (the graph's Vector3 parameter with the wanted velocity, x and z), `predict.current` (velocity now; without it the character is taken to move as asked), `predict.facing`, `predict.halflife` (0 to 5 s, default 0.3). With `predict.velocity` set, every trajectory channel without an explicit `bind.<channel>` is filled from the prediction at each of its offsets; an explicit binding wins. Validation refuses `predict.current` / `predict.facing` without `predict.velocity` and a halflife out of range. Nothing is hardcoded to a clip, a speed or a name: the offsets come from the database's schema.

Tests: `PoseDriveTrajectory` (closed forms against the integral, zero halflife, past, facing, bad input) and `PredictedPathTest` (a player who asks for 2 m/s gets the clip that covers 2 m in a second; a slow response keeps the current clip; a binding beats the prediction; validation).

Left of P4: a movement selector that maps game inputs to wanted velocity from data, trajectory correction toward a path, and the Locomotion / Speed / Direction / State nodes (each needs the movement categories' text first).

## 12. P4.2 Movement categories as data (2026-12-05)

User direction: PoseDrive is motion matching for the whole character, not only locomotion: traversal, slide, jump, interaction and every transition must work through the same system. So a movement category is deliberately not "a kind of locomotion": it is data that says when a set of poses applies, and the node only selects poses by tag.

`posedrive_movement.h` (engine-free): `MovementCategory` is read from text `speed=0.2..1.6; direction=-45..45; param.sliding=1; param.height=0.5..2; tags=walk,jog`. `speed` and `direction` read the wanted velocity (direction in degrees from where the character faces; `150..-150` goes through 180); `param.<name>` reads a number of the graph (a switch is 0 or 1); at least one is needed; `tags` are the schema tags that serve it. `MovementSelector::Select` picks the most specific category that contains the state (most conditions, then the smaller speed span, then direction span, then declaration order) and keeps the current one while the state is inside its limits widened by the margins, so a speed at a boundary does not flicker. Nothing knows a name or a count; a category list for locomotion, for a jump's phases, for a vault or for an interaction is the same kind of data.

Node (`posedrive.pose_search`): settings `category.<id>`, `movement.velocity` (or `predict.velocity`), `movement.speedMargin`, `movement.directionMargin`, `movement.parameterMargin`. Each search is limited to the poses of the chosen category (the schema must have its tags; validation names what is wrong, refuses duplicate ids and `requireAnyTags` beside categories). When the playing pose no longer passes the filter (the category changed) the node leaves it at once (`FilterExcludesPlaying`) instead of waiting for a margin of improvement. With no category fitting the search is unrestricted and the decision says so. The graph host now passes the graph's numbers to nodes (`StepInput.numberParameter`).

Tests: `PoseDriveMovement` (text, strictness, wrap-around directions, specificity, hysteresis, parameter-only categories), `MovementCategoryTest` (a velocity picks the poses; a graph number alone picks them; nothing fits; validation).

How the rest of the user's list maps onto this, honestly: jump, slide, interaction and transitions are authored as clips tagged in the database plus categories keyed on the graph's own state; that part works now. Traversal needs knowing the obstacle (height, gap, ledge), which is the environment analysis of Phase 5/6; its output will arrive as graph parameters, which categories already read. Not done: the Movement and Trajectory editors, trajectory correction toward a path, the Locomotion/Speed/Direction/State graph nodes (they would be this node with presets), paired interaction clips (Phase 7), environment analysis (Phase 5).

## 13. P4.3 Path following (2026-12-05)

`PathVelocity` (posedrive_trajectory.h, engine-free) turns "go there" into a velocity: from the character's world position (x, z) to a target, at `speed`, falling off in proportion to the distance inside `arrivalRadius` (so it arrives rather than overshoots), zero inside `stopRadius`, rotated into the character's frame by its yaw (`ToCharacterFrame`; yaw in radians, 0 along +Z, positive toward +X). Non-finite input is standing still.

Node settings: `path.position` and `path.target` (Vector3 graph parameters, both or neither), `path.heading` (number parameter with the yaw; without it the character is taken to face +Z), `path.speed` (default 1.5), `path.arrivalRadius` (0.5), `path.stopRadius` (0.05). The velocity it gives is what `predict.velocity` would have given: it feeds the predicted trajectory channels and the movement categories. Setting both `path.target` and `predict.velocity` is refused. Tests: `PoseDrivePath`, and `PredictedPathTest` (far target picks the fast clip, a target a quarter metre ahead picks the slow one, a missing parameter is reported, validation).

Limits, stated plainly: a path is one target at a time; a game that walks a list of waypoints advances the target parameter itself. There is no obstacle avoidance or navigation (Phase 5/6 territory), and the Trajectory Editor is not built.

## 14. Phase 5, slice P5.1: the physics seam (S4) (2026-12-05)

Audit: the engine already has `IRaycastSystem` (exact ray against box, sphere and capsule colliders, layer mask, ignore lists, deterministic ties) and `ShapeCastSystem` (sphere cast exact against sphere and capsule colliders, conservative against boxes; capsule and box casts conservative). Plugins could not reach any of it: the ABI had no physics service.

Done: `ae.physics.v1` (`PluginSDK/Expose/ae_physics.h`; `raycast`, `sphereCast`, `capsuleCast`; capability `ae.physics.query`), implemented in `PluginRuntime` over the engine's systems and bound by EngineCore to its entity manager and raycast system (`BindPhysics`, `UnbindPhysics`). Bad input and no world answer "nothing"; a hit says when it is conservative or started inside. `ae_plugin.hpp` has `ae::Raycast`, `ae::SphereCast`, `ae::CapsuleCast`. Tests: `PluginPhysicsService` with a fixture plugin that asks a real world (a box collider) and checks distance, normal, layer mask, bad input, conservative and inside flags.

Next in Phase 5 (not started): the environment probes in PoseDrive built on this service (ground height and slope under the character, a wall ahead, a ledge, head clearance), reported as graph parameters the movement categories can read. Limit to remember: a box collider is approximated by its widened world bounds in sphere and capsule casts, so probes on rotated boxes use rays.

## 15. P5.2 Environment probes (2026-12-05)

`posedrive_environment.h` (engine-free): `ProbeEnvironment(position, heading, settings, castRay)` measures what is around a character with six rays: the ground under the feet (height above it, slope in degrees from the normal), a wall ahead at waist height (its distance, and the height of its top by a second ray cast down from above it, capped at `maxObstacleHeight`), the ceiling overhead (head clearance) and the ground a step ahead (the drop). A ray that hits nothing reads as its range. It is +Y up and does not know the engine: the node is handed a ray function.

Numbers a category reads: `env.groundHeight`, `env.slope`, `env.wallDistance`, `env.obstacleHeight`, `env.headClearance`, `env.dropAhead`, for example `category.vault = "param.env.wallDistance=0..1.2; param.env.obstacleHeight=0.5..1.4; tags=vault"`. That is how a vault, a mantle, a slide under something, a step down or a jump is told apart from walking, with the clips tagged in the database: the engine chooses nothing by name.

Node settings: `probe.position` (Vector3 parameter, the feet in world space), `probe.heading` (number parameter, yaw), `probe.layerMask`, and the distances (`probe.stepUp`, `groundRange`, `waistHeight`, `wallRange`, `maxObstacleHeight`, `ceilingRange`, `ledgeDistance`, `ledgeRange`). Validation refuses an `env.` number that does not exist and a category that reads one without `probe.position`. A host with no physics, or a missing parameter, is said in the decision and the search stays unrestricted. The plugin's graph node feeds the probe from `ae.physics.v1` (capability `ae.physics.query`).

Tests: `PoseDriveEnvironment` (flat ground, airborne height, a wall with its height and distance, taller than the limit, a low step, a low ceiling, an edge, a slope, bad input, names) on a fake world of boxes, and node tests where a wall ahead makes the character pick the other category and turning round undoes it.

Limits, plainly: the rays also hit the character's own collider unless `probe.layerMask` leaves its layer out (the ABI has no ignore-entity); a wall is anything steeper than a ramp at waist height, so a fence with gaps is a wall only where the ray lands; obstacle height is one column behind the wall, not a scan of its top. Wall run and climb need a lateral wall probe (left and right), which is not built. Not yet exercised in the real editor: there is no play session with colliders in the demo project.

## 16. P5.3 Clip capabilities and the feasibility filter (2026-12-06)

A clip can say where it may be played. Each clip of a Pose Database document has `requirements`: up to 16 lines such as `env.wallDistance=0.2..1.0` or `airborne=1` (a name, then a value or a range). They are saved in the `.aeposedb` clip rules (`requires`, written only when non-empty), parsed by `ParseRequirement` (posedrive_movement.h), validated by the asset loader (name length, min ≤ max) and carried into the library (`LibraryEntry.clipRequirements`; `LibraryCode::InvalidRequirement` refuses a line it cannot read). A requirement may name an `env.*` probe number or any graph number parameter.

The node decides per search which clips are playable now. The first design post-filtered the nearest 64 rows, and that was wrong: all 64 can belong to one refused clip, hiding a playable one. The search now takes the allowed clips itself. ABI v4: `PdSearchRequest` (64 bytes) gains `allowed_clip_count` and `allowed_clips` (one byte per clip; empty allows all; a row whose clip lies beyond the bytes is refused). Rust `Filter` checks the clip in the linear, KD and VP paths; the C++ `SearchFilter.allowedClips` is part of the cache key and is copied into the cache entry. A playing pose whose clip stopped being feasible is left at once (`FilterExcludesPlaying`); when no clip is playable the node reports `NoCandidate` and the note says how many clips were refused.

Tests: Rust matrix over all index kinds and kernels with clip allow-lists (4-clip images), `ClipRequirementTest` (6), the cache keyed on the allowed clips, asset and document round trips. Limits: validation of `env.*` names needs the probe settings; there is no editor for requirements yet (only the document and asset text); requirements are checked per search, so a clip whose condition flips between searches is left at the next search, not mid-frame.

## 17. P5.4 Lateral wall probes (2026-12-06)

`ProbeEnvironment` now also casts two rays at waist height, to the character's left and right, and reports `env.wallLeft` and `env.wallRight` (metres; `probe.sideRange`, default 1.5, when no steep surface is there). They are what wall run, wall slide or squeezing along a wall read: `param.env.wallRight=0..0.8`, or the same as a clip requirement. A surface counts as a wall by the same rule as the front ray (it faces sideways more than up). Facing +Z, +X is the right hand. Tests: wall on the right, turned around it is on the left, beyond the range, a step below the waist. Limits as before: one ray per side at one height, and the character's own collider is excluded only through `probe.layerMask`.

## 18. Phase 4b: Pose Router (added 2026-12-06 on the user's request; P4b.1, P4b.2 and the editor P4b.3 done)

Why: today one Pose Search node searches one database, and the movement categories only narrow it by tags. A real character has many databases (idle loops, idle transitions, locomotion loops, locomotion transitions, in-air, slide, crouch...) and the choice between them depends on state. The user showed a table-driven chooser from another engine (a recorded editor session) and asked for the same capability in ours, under our own name and with a better UX. Name: **Pose Router** (asset `.aeposerouter`); a row is a **route**. Nothing of the other product's names, layout or assets is copied; only the capability: a table whose first matching row decides the result.

What the table is, from the recording (capability only): rows have a result (a database or a clip set, or another table nested inside a row) and one cell per condition column; a column reads one input value (an enum such as stance, gait, movement direction, movement mode; or a number); a cell is `= value`, `Not value` or `Any`; rows are tried top to bottom and the first row whose cells all hold wins; the table declares typed inputs and outputs; a debug target shows which row matched at runtime; tables can be nested (a row's result is a table that decides again).

Our design:
- **Asset** `.aeposerouter` (engine asset kind `PoseRouter` = 21, `AE_ASSET_KIND_POSE_ROUTER`; the engine stores the JSON text and checks only that it is an object whose `id` is the router id, the plugin validates the table), strict JSON like the other assets. Columns are named inputs with a kind: enum (values listed in the asset, so no hardcoded state names in code), number (range cells `a..b`, like categories), flag. Inputs are read from graph parameters by name, the same way `bind.*` and `category` conditions read them now. Cells: equals, not equals, any, one-of, range. Result: a pose database name, a tag filter to apply, or a nested router.
- **Node:** the Pose Search node gets `router` instead of a single `database`; the router returns the database for this frame. Switching databases uses the existing minimum-switch and blend settings so a route change does not pop. Movement categories keep working inside the chosen database.
- **Router Editor** (a tab in the same window as the Database editor, plus its own asset window): table with sticky result column and condition columns; add column from a list of known graph inputs; cells are dropdowns, not text; rows can be dragged, duplicated, grouped and folded (idle, locomotion, in-air...); **bulk fill**: pick a pattern (for example stance x gait x direction) and generate all the rows at once instead of editing 40 rows by hand; search box and column filters; **live test strip**: set the inputs with dropdowns and the matching row lights up, with the reason a higher row did not match; **problems list**: unreachable rows (a row above already covers it), uncovered combinations (no row matches), empty or missing results, with a click to jump to the row; per-row hit counters from a play session. Nested routers open in a breadcrumb path.
- **Honest scope:** the editor is built only when the user says "go". The data model, evaluation and node integration (engine-free, tested) come first; the editor follows, as in the other phases.

Tests planned: first-match order, Not/Any/one-of/range cells, nested routers, missing input (a row that needs it is skipped and the reason says so), unreachable and uncovered detection, JSON round trip with strict errors, equivalence with an equivalent set of categories, node switching without a pop.

### 18.1 What is built (2026-12-06)

P4b.1, `posedrive_router.h` (engine-free): `Router`, inputs (enum, number, flag), cells (any, is, not, oneOf, noneOf, range, outside), routes with a database or a nested router as the result; `ValidateRouter`; strict `ParseRouter` and `WriteRouterJson` (round trip); `EvaluateRouter` (first row that holds, a missing input skips the rows that need it and is reported, a nested router that matches nothing falls through to the next row, loops and depth over 8 are stopped); `CheckRouterRow` (why a row did not hold); `AnalyzeRouter` (rows that can never win and examples of combinations nothing accepts, by looking at every enum and flag value and, for numbers, around every range edge; it gives up above 200000 combinations); `RouterLibrary` (thread-safe, shared entries).

P4b.2: the engine asset kind and `pose_router_asset.h/.cpp` (envelope, registry row, cooker check, SDK kind number); the Pose Search node takes `router` instead of `database` (exactly one), `router.hold` seconds (default 0.15) before it follows a changed route so an input hovering at a boundary does not make it hop between databases, reasons `NoRoute` and `RouteChanged`, `LastDecision().route` ("router/row") and `DatabaseName()`; settings are validated against every database the router can give; the plugin loads `.aeposerouter` files of the project next to the databases (`LoadedRouters()`, reloaded when the file changes, dropped when it goes away), and a node naming a router loads the router and the databases it names.

Tests: `PoseDriveRouter` (11), `RouterNodeTest` (5), `PoseRouterAssetTest` (5), and the runtime loading test now also loads a `.aeposerouter` from a project through the real plugin library and plays from it.

P4b.3, the Router Editor: `RouterDocument` (`posedrive_router_document.h`, engine-free: every edit is applied to a copy, validated, then kept as one undo step; inputs, values, cells, rows, results; `BulkFill` makes a row for every combination of chosen enum/flag inputs, named from a `{input}` template, skipping combinations that have a row, capped; `Problems()` and `Test()` that says which row wins and why the others did not) and `RouterEditor` (`posedrive_router_editor.cpp`, a window: the route table with one column per input, a click on a cell opens its menu (any, is, is not, one of, none of, range, outside), a click on the Row column opens the row menu, a click on the result column picks a database or another router, inputs pane, test strip with a value per input, problems list). `.aeposerouter` is an asset type under + Add > Animation with its own icon (`Icon::PoseRouter`) and an asset table entry. What the editor needed from the engine UI: tables report the column of a click (`AE_EVENT_CELL`, `column` on activate/context), `Table::Sortable(false)` keeps the order the plugin gives (a router's row order is its meaning). Not done: clicking a problem does not select its row (the SDK has no table selection setter), hit counters, per-row tag filters. A route changes the database only; the movement categories inside the chosen database keep working as before.

### 18.2 Movement categories in the Pose Database (2026-12-06)

Categories now live in the Pose Database asset (`movement` key, up to 64, each id plus the same text the node accepts: `speed=a..b; direction=a..b; param.x=a..b; tags=t1,t2`). `PoseDatabaseDocument` edits them (`SetCategories`, `CategoryProblem`); the runtime library carries them per entry; the Pose Search node uses the node's own categories when it has any and the database's otherwise (`EffectiveMovement`). `FormatMovementCategory`, `MovementCategoriesOverlap`, `AmbiguousMovementCategories` and `EnvironmentNames()` support the editor.

The **Movement** tab (fourth tab at the bottom of the Database editor, `MovementPane`): one card per category (speed and direction ranges, conditions on environment or graph numbers, the schema tags it searches; rename, duplicate, remove), a warning when two categories overlap at the same size, and a "Try it" panel with plain sliders that shows which category wins and how many clips with requirements the made-up environment refuses. Every edit is one undo step in the document.

Not yet: the clip requirements badge/editor, the Trajectory view, a screenshot of the tab in a running editor.

## 19. Names list from the user (2026-12-06): audit, renames, order

The user sent a list of subsystem and channel names and said: audit first, add only what is missing, rename anything that looks borrowed, one `.h` + `.cpp` pair per name, flat folders, leave every `interaction*` entry out, then update this roadmap. Result of the audit (files are in `Modules/Runtime/{Expose,Internal}` unless noted):

Rule from the user: every name is exactly one `.h` and one `.cpp`. Names that match another engine are changed (shared scaling, facing angle, clip time, joint distance, gait phase, curve value, time to marker, channel group, alignment pad, time-warp copies); the `posedrive_` prefix and the build-key, pose-history, mirror-table and clip-markers names stay.

### 19.1 Subsystems

| User's name | Status | Our name / file |
|---|---|---|
| motion matching (node) | exists | `posedrive_pose_search_node` |
| motion matching library | exists | `posedrive_library` |
| asset sampler, sampler library | exists | `posedrive_clip`, `posedrive_database_builder`, Library/`posedrive_ae_clip` |
| asset index, index | exists (Rust KD/VP/linear) | `posedrive_search`, `posedrive_database` |
| constraints, filter | exists (tags, clip requirements, allowed-clip list) | `posedrive_movement`, `posedrive_pose_search_node` |
| trajectory types, trajectory library | exists | `posedrive_trajectory` |
| setting, define, module, result | exists | `posedrive_config`, `posedrive_schema`, `posedrive_api`, `posedrive_search` |
| derived, derive key | derived data = the cooked `.pddb`; the key is missing | new `posedrive_build_key` (hash of schema + clip ids + clip content + builder version; decides "database is stale", skips a rebuild when nothing changed) |
| history collector, history collector node library, history attribute | missing | new `posedrive_pose_history` (ring buffer of recent root and joint samples) + the history channels in 19.2; the graph node lives in `posedrive_pose_search_node` |
| normalization set (renamed: shared scaling) | missing (each database normalizes alone) | new `posedrive_shared_scaling` (shared mean/deviation for several databases so their costs compare; the Router needs this to compare across databases) |
| mirror data table | missing | new `posedrive_mirror_table` (left/right joint pairs and axis from data; the builder adds mirrored copies of clips, flagged in the row) |
| animation notifies | engine has `AnimationEvent` (id + time) | new `posedrive_clip_markers`: reads the clip's events as markers (blocked ranges, time-to-event, phase marks); no new event system |
| feature vector helper | extraction lives inside the builder | new `posedrive_feature_vector` (extraction split out so the history, the builder and the tests share it) |
| interaction validator, utils, subsystem, library, island, asset (6 names) | dropped by the user | not built; Phase 7 and 8 in section 4 stay out of scope until the user brings them back |

"filter crash logs" is not a feature (it is a log filter), so it is not built.

### 19.2 Feature channels (kinds beyond the five existing ones)

Existing: joint position, joint velocity, root velocity, trajectory position, trajectory facing. To add, each with its own tests, in this order (a new kind is added at the end of the enum, so existing schemas, databases and their layout hashes do not change; a database that uses a new kind carries it in its layout hash, so a query for a different layout is refused as before):

1. `FacingAngle` (root facing as an angle at an offset), `ClipTime` (time inside the clip, optionally wrapped for loops), `JointDistance` (distance between two joints, or a joint to the ground).
2. `JointRotation` ("pose": a joint's rotation as a 6D value), `JointAcceleration`, `AngularVelocity`.
3. `GaitPhase` (gait cycle phase from the foot joints, as sine and cosine), `FootContact` (a foot is on the ground, from height and speed).
4. `CurveValue` (a named clip curve value) and `TimeToMarker` (seconds to the next marker with a given id; needs `posedrive_clip_markers`).
5. `History` kinds: past root position, past velocity, past facing (needs `posedrive_pose_history`).
6. `ChannelGroup` (several channels with one shared weight) and `AlignmentPad` (zero dimensions to align rows); both are schema features, not data.
7. `TimeWarpCopies` is not a channel: it becomes a builder option (time-warped copies of a clip), done with the mirror table.

### 19.3 Order (each step: build, tests, Audit, commit)

A. channels group 1, B. channels group 2, C. `posedrive_feature_vector` split, D. channels group 3, E. `posedrive_build_key`, F. `posedrive_shared_scaling`, G. `posedrive_mirror_table` + builder mirrored copies, H. `posedrive_clip_markers` + channel group 4, I. `posedrive_pose_history` + channel group 5, J. group/padding. The Movement tab clip-requirement badge, the Trajectory view and the Environment Analysis editor stay after these, and Phases 6-10 are unchanged except 7 and 8 (interaction) are on hold.

### 19.4 Router in the Entity Editor (2026-12-06)

The Pose Router now behaves like the Pose Database: opened from the level editor's asset table it gets its own window; in an Entity Editor the tab row has a second slot ("Pose Router") beside the database slot, and the router opens as a tab of that row (save, dirty mark and close prompt like the database tab). The choice is remembered beside the entity in `<entity>.poserouter` (same format as `<entity>.posedrive`) and reopened with the entity. Build verified; not yet seen in a running editor.

### 19.5 Step A done: FacingAngle, ClipTime, JointDistance (2026-12-06)

Three one-value channel kinds (`facingAngle`, `clipTime`, `jointDistance` in the schema JSON). `jointDistance` names two joints (`joint`, `otherJoint`; the second is refused on every other kind, and the two must differ). Rust: extraction in `extract.rs` (the angle uses an own `atan2` because the crate is `no_std`, tested against the standard library to 1e-11 in every quadrant), the feature block grows a second joint (20 bytes), ABI version 5. C++: schema, compile, JSON, layout hash (the second joint is hashed only for the kind that has one, so older databases keep their hash), the channel dialog of the database editor (new kinds and an "Other joint" field), and the Pose Search node binds a one-value channel to a number parameter (`bind.<channel>`, `.<n>` per offset) instead of a Vector3. Tests: Rust 43, schema (3 new), native extraction, and a node test that asks a ClipTime database for 2 s and 0.5 s.

### 19.6 Step B done: JointRotation, JointAcceleration, AngularVelocity (2026-12-06)

`jointRotation` (6 values: the joint's local X and Y axes as unit vectors in the root's frame; no wrap-around, no quaternion sign ambiguity), `jointAcceleration` (second difference of the joint's position, root frame; a row needs both neighbours, so the ends of an open clip are dropped) and `angularVelocity` (axis times radians per second from the turn between the neighbouring samples, short way round). The clip view now carries the joints' world orientations (`PdClipView.joint_rotation`, null unless a block reads them, unit-length checked); ABI version 6. The builder supplies orientations only when the schema has a kind that reads them. A character turned about the vertical axis gives the same rows (tested at builder level with a turned foot). The Pose Search node refuses to bind a channel wider than a Vector3 (the rotation) and says to leave it unbound, which keeps the playing pose's own values. Tests: Rust 46, schema, native extraction and the builder's turned-character test.

### 19.7 Step C done: posedrive_feature_vector (2026-12-06)

The clip-to-numbers part of the builder is now its own `.h`/`.cpp` pair, `posedrive_feature_vector`: `PoseSkeleton`, `ClipRig` + `ResolveRig`, `SampleCountFor`, and `SampleClip` (root position and facing, joint positions, joint orientations only when a block reads them) giving a `SampledClip` that hands the native extractor its `ClipSamples` view. The builder calls it per clip; nothing else changed in behaviour (the existing builder tests pass unchanged). The pose history (step I) reuses the same pose reading. New tests: `posedrive_feature_vector_tests.cpp` (sample counts, the rig and its missing-joint messages, sampling with and without orientations, an unsampleable clip).

### 19.8 Step D done: FootContact and GaitPhase (2026-12-06)

`footContact` (1 value): 1 at the lowest height the joint reaches in the clip, falling to 0 at `height` metres above it (schema field `height`, above 0 and at most 2; every other kind must leave it out). The ground is the joint's own lowest point in the clip, so no ground level is assumed. `gaitPhase` (2 values) from two feet (`joint`, `otherJoint`): how far the first foot is ahead of the second along the heading, and how fast that is changing, each over its largest magnitude in the clip; for a steady stride that is the sine and cosine of the phase (tested on a synthetic stride to 2%). A foot pair that never moves gives zeros, not NaN. Both normalize with whole-clip numbers, so they are computed in the Rust extractor, which sees the whole clip. The feature block carries `parameter` (24 bytes), ABI version 7; the height is hashed into the layout only for the kind that has it. A two-value channel binds to the x and z of a Vector3 in the Pose Search node. The channel dialog has a Height field. Honest limit: both are as good as the feet joints are named well in the schema; a clip whose feet never touch down gives a contact that is 1 at its own lowest point anyway.

### 19.9 Step E done: posedrive_build_key (2026-12-06)

A build key is a 64-bit FNV-1a hash of everything a build reads: the schema (serialized), quantization, index choice, the conformed flag, and for every clip its id, loop flag, tags, tag ranges and the sampled skeleton (the four float arrays at every sample time). `BuildKeyHasher` is fed by the builder from the clips it samples anyway, and `ComputeBuildKey` feeds the same hasher from clips it samples only for the key, so the two agree by construction (tested). The key is stored as an optional `buildKey` hex string in the database metadata; old files without it still load and read as "unknown". `BuildRequest::skipIfCurrent` makes `StartBuild` compare the key of the file at `output` with the key of the request and finish at once with `BuildReport::upToDate` when they match; the Database editor does that on Build and has File > Rebuild Anyway. `kBuilderKeyVersion` must go up whenever extraction, normalization or packing change meaning. Honest limits: a database made by incremental update carries no key (the next build runs in full); with `IndexChoice::Auto` the key is the same for any index the timing picks, so the file bytes may still differ between machines.

### 19.10 Step F done: posedrive_shared_scaling (2026-12-06)

`SharedScaling` (layout hash, one mean and one spread per dimension), `ScalingOf(database)`, `ScalingFits` and `MakeSharedScaling(schema, clips, options, problem)`, which builds once from the union of the clips and returns that scaling. `BuildOptions::scaling` makes a build normalize with it (stored value `((raw - mean) / std) * weight`, through the writer's existing fixed-normalization path), so databases built with the same scaling hold rows in one space: the same raw pose gives the same numbers in each (tested), and the rows equal those of a database built from all clips together. A scaling of another layout or with a zero/non-finite spread is refused with `BuildCode::ScalingMismatch`. The scaling is part of the build key. Honest limits: library level only for now (the Database editor and `Api::BuildRequest` do not offer it; the Router comparison UI is where it is wanted, and pooling samples every clip, which is too slow for the UI thread); an incremental update keeps the database's own scaling and ignores `options.scaling`.

### 19.11 Step G done: posedrive_mirror_table, mirrored and time-warped copies (2026-12-06)

`MirrorTable` (plane `x` or `z`, list of left/right joint pairs, all from data; validated, JSON round trip, strict parse). `BuildClip::addMirrored` (needs `BuildOptions::mirror`) adds a mirrored copy; `BuildClip::timeWarps` (each 0.25 to 4, not 1, not repeated) adds copies played at those speeds, and the mirrored copy gets them too (`TimeWarpCopies` is not a channel, as planned). A mirrored copy is the clip sampled with each paired joint reading its partner, then reflected in the plane (positions, root facing, orientations); a character that is already symmetric gives rows identical to the original (tested), and in an asymmetric stride the left-foot channel reads the right foot. A copy is a database clip of its own with the id of its source plus `mirrored` / `speed` in the metadata (stored only when not the default, so old files load unchanged); row times are in the copy's own time and tag ranges stay in source time (tested: a 0-1 s range on a 2x copy tags 16 rows). The key (step E) covers the copies. `Api::BuildRequest` carries `mirrorPairs`, `mirrorAxis` and per-clip `addMirrored` / `timeWarps`; `UpdatePoseDatabase` refuses copies on added clips but carries and removes (with their source) the copies a database holds. Runtime: the library binds a copy to its source's asset; the node plays a time-warped copy with `time * speed` and `speed * playbackSpeed`, and remembers which copy it chose, so it does not mistake it for its source. Honest limits: the engine's graph playback has no mirror flag, so the node never selects a mirrored copy (the rows are there for tools and for when the host can mirror); the Pose Database editor now sets them (§21.20); paired joints are assumed to share one local-axis convention.

### 19.12 Step H done: posedrive_clip_markers, TimeToMarker and CurveValue (2026-12-06)

`PoseClip` now has `Markers()` (an id at a time, the engine's animation events) and `Curves()` (named keyed values), both empty by default. `ae.animation.v1` is version 2: `eventCount` / `clipEvent` (appended members; a plugin checks `header.version` and `structSize` first, and an older host just gives no events), the SDK's `ae::Clip::Events()` reads them, and the plugin's clip adapter turns them into markers (host test: events read, out-of-range index refused). `posedrive_clip_markers` holds `SecondsToMarker` (next marker of an id, wrapping on a looping clip), `ValidateCurve`, `CurveValueAt` (linear, held at the ends, wrapping) and `ComputeSignals`, which makes one value per sample per series. Two channel kinds (`timeToMarker`, `curveValue`; schema fields `signal` and, for time to marker, `horizon` of at most 10 s): time to marker is the seconds to the next marker over the horizon, capped (1 means none ahead; a clip without that marker always gives 1); in a time-warped copy it is in the copy's own time. Series are shared by name and horizon, enter the layout hash only when a schema has some (older databases keep theirs) and the build key. Rust: kinds 13 and 14 read a per-sample series (`Block.joint` indexes it), `PdClipView` grows `signal_count` and `signals` (56 bytes), ABI version 8, 49 tests. Offsets work on both (a future marker or curve value). A one-value channel binds to a number parameter in the node as before; the channel dialog has Signal and Horizon fields. Honest limits: the engine's clip format has no curves, so no shipped clip gives any and `curveValue` fails a build with "The clip has no curve named ..." for them (it works for any `PoseClip` that supplies curves, tested); marker ids are matched exactly; there is no marker authoring in the editor, only what the clips' events hold.

### 19.13 Step I done: posedrive_pose_history and history channels (2026-12-06)

`PoseHistory` (`posedrive_pose_history.h/.cpp`) is a bounded record of the root's world position (x, z) and heading: `Record(time, position, heading)` and `Sample(secondsAgo)`, which gives where the character was in the frame it has now (position, facing), and its velocity then in the frame it had then (a ±0.05 s span, one-sided at the ends). Interpolated linearly, heading by the shortest way round; at most 10 s and 4096 samples; a time that does not move forward, or a non-finite value, starts the record over (a teleport is not a fast move). No new channel kinds: a "history channel" is an existing `trajectoryPosition`, `trajectoryFacing` or `rootVelocity` channel with a negative offset. The Pose Search node has `history.position` (Vector3 parameter, world), `history.heading` (number parameter, radians; default 0) and `history.seconds` (0.1 to 10, default 2). With `history.position` the node records every step and fills each unbound channel's negative offsets from the record instead of the straight-line guess; offsets the record does not reach yet keep the prediction and the decision message says so; a missing parameter is named and clears the record. Explicit `bind.*` still wins. Tests: 10 for the record, 5 on the node (fast and slow walkers pick the clip they came from, not-reached note, missing parameter, validation). Honest limits: planar only (the vertical axis is not recorded); the record is per node, so a node copy or a database change keeps recording but a node that is re-created starts empty; non-negative offsets are untouched.

### 19.14 Step J done: channel groups and alignment pads (2026-12-06)

Both are schema features. **Groups**: `groups: [{id, weight, channels: [ids]}]` (at most 32; weight 0 to 100, default 1). A group's weight multiplies the weight of each channel in it when the schema is compiled, so a set of channels is turned up or down with one number; a channel is in at most one group, ids must exist, ids are unique; a schema without groups serializes exactly as before (no `groups` key), so older build keys and layout hashes do not move, and a group of weight 1 changes no number. **Alignment**: a channel may say `alignTo` (1, 2, 4, 8 or 16; default 1 and not written): zero dimensions are put in front of it so it starts on a multiple of that. The pad is a block of the new internal kind `AlignmentPad` (15, one dimension, weight 0, never nameable from a schema or file); Rust writes 0 for it (51 tests, ABI version 9, C++ expects 9). Pads count toward the 256-dimension limit and are in the layout hash; the stored column is constant, so it is std 1, value 0 and never moves a distance. `FeatureBlock::channelIndex` tells which channel a block is of (-1 for a pad), so the library's channel spans are made from the compiled blocks and stay right when pads shift dimensions (tested: velocity at 0, pad at 3, path at 4). The editor's channel dialog has Group, Group weight and Align to; renaming or removing a channel keeps the groups valid and drops a group left empty, and the statistics line counts padded dimensions. Tests: 12 in `posedrive_channel_group_tests.cpp` (weights, hash and text unchanged without groups, round trip, every refusal with its field, file errors, alignment rules, dimension limit, a real build with a library). Honest limits: the group weight is one number for the whole group, edited from any member's dialog; a group cannot yet be edited or removed without a member channel; alignment is per channel start only (no end padding).

## 20. Phases 6, 7 and 8 split into steps, with code names (2026-12-06)

The user asked where Traversal and the Interaction names went. Interaction and Takedown were set aside earlier; they are back in scope now and planned below. Rules that hold for every step: one `.h` + one `.cpp` per name (flat `Expose/` and `Internal/`), no kinds, heights or clip names in code (everything is data: schema, rule tables, clip capabilities), names that look like another engine's are changed, each step is audited first, tested, verified (AETests full log, AEditor build, test_aebt) and then committed. Editors come at the end of each phase and only when the user says go.

### 20.1 Phase 6 Traversal (prefix `posedrive_traversal_`)

| Step | Name (files) | What it is |
|---|---|---|
| T1 | `posedrive_obstacle_shape` | Measures an obstacle ahead from the physics service: height, width, depth, ledge reach, landing space, tight-space width. Numbers only, no presets. Builds on the existing environment probes. |
| T2 | `posedrive_traversal_rules` | Data table (a `.aetraversal` file): which clip capabilities a traversal needs (obstacle height range, clearance, landing space, reach), so "vault", "mantle", "climb", "crawl" and the rest are rows of data, not code. Validator reports a row no clip can serve. |
| T3 | `posedrive_traversal_library` | The clips that serve each row, with their capabilities, checked against the pose database's clips; reports clips that fit no row. |
| T4 | `posedrive_traversal_search` | Given the measured obstacle, rejects every infeasible candidate and ranks the rest with the pose search (trajectory fitted to the obstacle). Exit test: infeasible candidates are never chosen in a scenario corpus. |
| T5 | `posedrive_traversal_node` | The graph node(s) that run it (part of Phase 9's catalogue). |
| T6 | `posedrive_traversal_editor` | Traversal Editor and viewport (when the user says go). |

### 20.2 Phase 7 Interaction (prefix `posedrive_interaction_`). The user's six names, renamed where they looked borrowed

| User's name | Code name | What it is |
|---|---|---|
| interaction asset | `posedrive_interaction_set` | The asset (`.aeinteraction`): a named set of paired or anchored clips with their anchors and contacts. |
| interaction library | `posedrive_interaction_library` | Loaded sets by id, like the pose database library. |
| interaction subsystem | `posedrive_interaction_hub` | The runtime service that finds a partner or anchor and starts a pair. |
| interaction validator | `posedrive_pairing_check` | Checks a set before it is used: both clips exist, anchors and contacts lie on the skeleton, durations match. |
| interaction utils | `posedrive_pair_math` | Anchor transforms, position and orientation matching, contact matching. |
| interaction island | `posedrive_pair_group` | Characters that move together for one interaction (two or more), their shared start time and end condition. |
| interaction search | `posedrive_interaction_search` | Picks the clip from position, direction and conditions. |
| paired sync, transitions | `posedrive_pair_sync` | Keeps the characters' clocks together; interruption and exit transitions. |
| editor | `posedrive_interaction_editor` | Interaction Editor and viewport. |

### 20.3 Phase 8 Takedown (prefix `posedrive_takedown_`)

`posedrive_takedown_set` (data: front, rear, side as rows chosen by the relative position, never by name), `posedrive_takedown_search` (relative position and orientation to rows), `posedrive_takedown_contact` (contact and alignment matching, reuses `posedrive_pair_math`), `posedrive_takedown_flow` (synchronization, interruption handling, exit transitions), `posedrive_takedown_editor`. Ragdoll handoff needs the engine's ragdoll; it is audited first and reported if the engine has none.

### 20.4 Order

Finish the open items of Phases 4 and 5 first (Movement tab badge, Trajectory view, Environment Analysis editor, mirror and time-warp UI), then Phase 6 T1 to T4, Phase 7, Phase 8, then Phase 9 (graph nodes for all of them) and Phase 10. The names above are proposals: the user can change any before its step starts.

### 20.5 Step T1 done: posedrive_obstacle_shape (2026-12-06)

`MeasureObstacle`, `MeasureGap` and `MeasureShape` (engine-free; given a ray function like the environment probes, +Y up, heading as yaw) measure what is ahead in plain metres, with no preset heights. Obstacle: the face is the nearest steep surface among forward rays at `faceHeights` (low ones find a curb, high ones something to climb); then `distance`, `height` (the top of the first column inside the face), `depth` (columns behind the face while the top stays within `topTolerance`), `leftExtent` / `rightExtent` / `width` (the face followed sideways at the ray that found it), `clearanceAbove` (room from the top to a ceiling), and what lies behind: `hasLanding`, `landingHeight`, `landingSpace` (level ground, at most `landingRange`). A column whose start lies inside something is moved up until it is out, so a beam higher up is never taken for the top. Honest flags say when a number is only a bound: `tallerThanScan`, `depthUnbounded`, `widthBeyondScan`. Gap: where the ground ends (`distance`), `width`, `drop`, `bottomless` (no floor within `gapDepthRange`), `hasFarSide` and `farHeight`; a step down shallower than `gapMinimumDrop` is not a gap. `ShapeValue` gives twelve numbers by name (`obstacle.height`, `obstacle.width`, `obstacle.landingSpace`, `gap.width`, `gap.drop` and so on) for the rules of T2. `ValidateShapeSettings` refuses settings that cannot work (and a step so small the scans would need more than 4000 rays); invalid settings or non-finite input give an empty shape. Tests: 19 (`ObstacleShapeTest`, `PoseDriveShapeNames`) on the fake world: all sides of a box, heights from 0.2 to 2.2 m, sheets on the ground ignored, unbounded, taller than the scan, wide face, a raised landing with short room, a beam above, a turned heading, bad input, gaps with and without far side, pits with a floor, a shallow step down, a curb ahead of a gap, names and settings. Limits: one face ray's column is followed (a face with holes or a sloped top reads by its first column and tolerance); rays hit the character's own collider unless the host's layer mask leaves it out; the node does not read `obstacle.*` / `gap.*` yet, that comes with the traversal search (T4).

### 20.6 Step T2 done: posedrive_traversal_rules (2026-12-06)

The `.aetraversal` file (`posedrive_traversal_rules.h/.cpp`) says when a way of getting past something is possible, as data. A rule set has an id and rules; a rule has an id the game chooses ("vault", "hop", anything: the code knows no such word), conditions and tags. A condition is a named number with a `min`, a `max` or both (an open end is absent): an `obstacle.*` or `gap.*` number of `posedrive_obstacle_shape`, an `env.*` probe number, or any number parameter of the graph. The tags are the pose tags that serve the rule. `EvaluateTraversalRules` returns every rule whose conditions all hold, in file order, each with a `margin` (the smallest distance from any number to the nearest limit it has, in that number's own unit; 0 on a limit; a bigger margin is a more comfortable fit, which T4 uses to rank), and names each number the caller lacked once (those rules do not fit). A number that is not finite never fits. Several rules can fit at once (a wall may be hopped, vaulted or mounted); nothing picks one here. `ValidateTraversalRules` refuses: bad ids, duplicate ids, a rule with no condition (it would fit everywhere), no tags, a condition with no end or min above max, non-finite limits, an `obstacle.`, `gap.` or `env.` name that does not exist, and a rule whose conditions on one name leave no value (it could never fit). `ParseTraversalRules` is strict (unknown fields, wrong types, missing fields, version, 1 MiB) and names the field. `CheckTraversalTags` reports against a pose database's tags each rule tag it lacks and each rule none of whose tags exists ("no clip can serve it"); `FindRepeatedRules` finds a rule that repeats an earlier one's conditions. Tests: 10 (the sample set of four rules round trip, all fitting rules with margins, margin order, missing numbers, non-finite, graph numbers, every refusal, file errors, tag check, repeated rules). Limits: tag-level only; whether a clip can really serve a rule (its own capabilities) is T3; the node does not read rule sets yet (T4); no editor (T6).

### 20.7 Step T3 done: posedrive_traversal_library (2026-12-06)

`CoverTraversal(rules, libraryEntry)` works out, once per database and rule set, which clips of a pose database can serve each rule. A clip serves a rule when some pose of it carries one of the rule's tags, the host can play it (a mirrored copy cannot yet, so those are left out; a time-warped copy can), and what the clip itself requires does not contradict the rule: for every number both name, the clip's requirement range must overlap the rule's range (a clip that needs `obstacle.height=2..3` never serves a rule that fits only `0.5..1.4`; a requirement on another number never contradicts). The result has, per rule, a `serving` byte per database clip (for the search's allowed list), the `conflicting` clips and a count; the `unserved` rules; and `problems` in words for an author: a rule tag the database does not have (from `CheckTraversalTags`), a rule no clip can serve, and a clip tagged for a rule whose requirements contradict it (with the number named). `ServingAny(ruleIndices, clipCount)` is the union for the rules that fit now, ready to be the allowed-clip list of the search (T4). `TraversalLibrary` keeps rule sets by id, thread-safe and shared like the router library (a set that fails `ValidateTraversalRules` is refused and changes nothing). Tests: 8, on a real database built with two vaults (one requires a height the rule never allows), a hop with a mirrored copy and a rule nothing serves; unknown tag, union, requirement on another number, no database, set replacement keeping the old set alive for its users, many threads. Limits: tag and requirement ranges only (the clip's own motion is not measured here); the shape numbers come from the probes at run time, so the real check that a clip's requirements hold now is T4; no editor yet (T6).

### 20.8 Step T4 done: posedrive_traversal_search (2026-12-06)

`PlanTraversal(rules, coverage, numbers, feasible, clipCount)` turns the measured surroundings into a limit on the search. It evaluates the rules (T2), orders the ones that fit by margin, and for each keeps the clips the coverage says serve it (T3) that the situation lets play now (each clip's own requirements checked against the same numbers). The result has the usable rules best fit first, the rules that fit but have no playable clip (`unplayable`, a hole in the author's data), a per-clip `allowed` list and a one-line `note`. `ShapeNumbers(shape, other)` answers the 12 shape names from a measured `SurroundingShape` and everything else from the graph/environment numbers. It decides nothing about which pose is best: the pose search still ranks the allowed clips by cost, so an infeasible clip is never a candidate.

Node wiring (`posedrive_pose_search_node`): new settings `traversal.rules` (rule set id), `traversal.request` (a graph number parameter; above 0.5 asks for a traversal; absent, a traversal is on whenever a rule fits; a request the graph does not answer counts as no request), `shape.faceRange`, `shape.maxHeight`, `shape.maxDepth`, `shape.gapRange`. They need `probe.position` (validated). Each search the node measures the shape with `MeasureShape` through the host's raycast and `probe.layerMask`, builds the numbers (shape, environment, graph), plans, and when active ANDs the plan into `allowedClips` and drops the movement category's `requireAny` (the traversal's poses carry the traversal's tags). While active, the playing clip is left at once if it does not serve the rule. Coverage is worked out once per (rule set, database) and kept. A missing rule set, no rays or no position are said in the decision text and the search carries on as usual. `CreatePoseSearchNode`/`ValidatePoseSearchSettings` take an optional `TraversalLibrary`; the graph node has `LoadedTraversals()`.

Tests: 8 on the plan (nothing fits, one rule, overlapping rules ordered by margin, clips refused by the situation, a rule that fits but cannot be played, a missing number, short coverage, shape numbers) and 6 on the node with a fake world (open ground is ordinary; a 1 m hurdle forces the clip tagged for it although the query asks for the other; a 2 m wall fits no rule; the graph request on/off/unanswered; a missing rule set; settings validation).

Limits, said plainly: nothing loads `.aetraversal` files at run time yet, because that needs a new asset kind in the engine's asset registry (like `.aeposerouter`); until then a rule set is put into `LoadedTraversals()` by code. The trajectory is not fitted to the obstacle (the query still comes from the graph's bindings and prediction). The probes hit the character's own collider unless the layer mask excludes it. No mirrored playback in the host.

### 20.9 Step T4b done: `.aetraversal` loads at run time (2026-12-06)

The limit named in §20.8 is closed. The engine has a new asset kind `PoseTraversal = 22` (`.aetraversal`), added the same way as `.aeposerouter`: envelope kind and range check, import source kind, registry rows (extension table and generic envelope list), `pose_traversal_asset.h/.cpp` (save/load; the payload is JSON text whose `id` must equal the rule set id; bounded id and size), the cooker case (a project cooks with its rule sets), and `AE_ASSET_KIND_POSE_TRAVERSAL 22u` in the plugin SDK header (an added constant, no struct changed). `ae.project`'s `readAssetFile` is generic, so it needed no change.

In PoseDrive, `ScanTraversals` (next to `ScanRouters`) loads every `.aetraversal` of the project into `LoadedTraversals()` by rule set id with `ParseTraversalRules`: again only when the file changed, a refused file is said once with its field, a file that went away drops its set, and `UnloadProjectDatabases` drops all. A graph node with `traversal.rules` triggers a scan when its set is not there yet.

Tests: 5 for the asset (extension and kind mapping, round trip, validation, an invalid asset is not written, another kind is refused) and the runtime loading test now saves a rule set into the project and checks that a node naming it does not report it missing, while a node naming another set says `"elsewhere" are not loaded`. Limits: the trajectory is still not fitted to the obstacle; no editor icon or thumbnail for the new kind (editor work, when the user says go); the Traversal Editor (T6) is not started.

### 20.10 Step T5 done: the traversal graph node `posedrive.traversal_search` (2026-12-06)

Audit first: graph nodes in this engine can read the graph's parameters and ask the graph to play a clip, but cannot write a parameter or an output, so a node that only "reports" a traversal to the graph is not possible without changing the graph service (not done). What a separate node adds is a different behaviour: the existing Pose Search node with traversal rules (§20.8) still searches normally when no rule fits; the new node type acts only while a rule fits. It is registered next to `posedrive.pose_search` and runs the same code with the setting `traversal.only` on (the type adds it; a hand-written `traversal.only` on the Pose Search node does the same). Validation: `traversal.only` needs `traversal.rules` (and so `probe.position`) and must be a switch. With nothing to traverse (no rule fits, the graph's `traversal.request` is off or unanswered, or no rays) it plays nothing, changes nothing and says `no traversal to play` with the reason; when a rule fits it searches only the clips that serve it. A clip already playing is not cut when the rule stops fitting (a vault in progress is finished by the clip, not by the node). The type is removed when the plugin unloads.

Tests: 2 on the node (open ground plays nothing, a hurdle plays the clip tagged for it; validation incl. a number is not a switch), and the plugin and run-time-loading tests now cover the new type (registered, validates, removed on unload, loads its rule set from the project and reports `no traversal to play`). Phase 6 is done except the Traversal Editor (T6, when the user says go) and the trajectory fit to the obstacle.

### 20.11 Phase 7 Interaction split into steps (2026-12-06)

Audit first: the engine's graph nodes read parameters and play a clip, so two characters acting together (a pair) is built from a pure core (math, data, search, sync), a service that finds the partner and starts the pair, and graph nodes (Phase 9). Names are those of §20.2; each is one `.h` and one `.cpp`, flat, no hardcoded animation mapping.

| Step | Name | What it is |
|---|---|---|
| I1 | `posedrive_pair_math` | Planar poses (position, yaw), compose/inverse/relative, placing a clip by its anchor, pose gap and tolerance, contact fitting (least squares on the ground), correction ramp. Engine-free. **Done (§20.12).** |
| I2 | `posedrive_interaction_set` | The `.aeinteraction` data: named roles, per role the clip, anchor (in the clip's root frame), contacts, start conditions, correction window; strict JSON reader and writer. **Done (§20.13).** |
| I3 | `posedrive_pairing_check` | Validator of a set against the clips: clips exist, durations match, anchors and contacts lie on the skeleton, roles complete; one line per problem. |
| I4 | `posedrive_interaction_library` | Loaded sets by id (like the traversal library) plus the new asset kind and loader. **Done (§20.18).** |
| I5 | `posedrive_interaction_search` | Picks the set and the roles from the relative position, direction and conditions of two characters (data, with margins like the traversal rules). **Done (§20.19).** |
| I6 | `posedrive_pair_group` | The characters that act together: shared start time, per-role placement from the anchor, end condition. **Done (§20.20).** |
| I7 | `posedrive_pair_sync` | Keeps the roles' clocks together; interruption and exit. **Done (§20.21).** |
| I8 | `posedrive_interaction_hub` | The runtime service that finds a partner and starts or ends a pair. **Done (§20.22).** |
| I9 | `posedrive_interaction_editor` | Interaction Editor and viewport. Done, see 21.15. |

### 20.12 Step I1 done: posedrive_pair_math (2026-12-06)

`PlanarPose{position, yaw}` with the same convention as the obstacle shape (+Y up, yaw 0 along +Z, positive toward +X). `Compose`, `Inverse`, `Relative`, `TransformPoint`; `PlaceByAnchor(worldAnchor, clipAnchor)` gives the clip root such that the clip's own anchor lands on the world anchor; `Gap` and `WithinGap` (ground metres, height metres, turn in radians, the turn always the short way); `FitContacts` finds the planar pose that carries a set of weighted source points best onto their targets (closed-form least squares: turn from the centred points, translation from the centroids, height the weighted mean), says when the turn cannot be known (one point, or all on one spot), and returns the weighted RMS residual; a non-finite point, no pair or zero weights fail without a result. `CorrectionWeight` is a smoothstep between two progress limits (an instant window waits for its moment), `CorrectionBetween` and `ApplyCorrection` spread the last offset and the shortest turn over the clip. No clip, skeleton or engine type is used.

Tests: 11 (the yaw convention, wrap, compose/inverse, relative, anchor placement, gap and tolerances, exact rigid contacts, weighted contacts with residual, one contact and unusable input, the ramp, the correction the short way). Limits: planar only (no pitch or roll: characters stand on the ground), contacts are points, not surfaces.

### 20.13 Step I2 done: posedrive_interaction_set (2026-12-06)

The `.aeinteraction` data and its strict JSON reader and writer (schema version 1). A set has an id, an optional `leader` role (default the first), 2 to 8 `roles`, `links`, `start` conditions and a `correction` window. A role has an id, the id of the clip it plays, an `anchor` (position and yaw in the clip's root frame, a `PlanarPose` of I1) and up to 16 `contacts` (id and position in the same frame). A link joins a contact of one role to a contact of another with a weight (above 0, at most 1000); it is what `FitContacts` takes later. Start conditions have the shape of a traversal rule's conditions (name, min, max); the numbers about the partner are `partner.distance`, `partner.height`, `partner.bearing` and `partner.facing` (`IsPartnerName`; another `partner.` name is refused), and any other name is a graph number. The correction window is the part of the clip (0 to 1) over which the last offset to the anchors is worked off; absent, it is the whole clip. Nothing names an animation: clips, roles, contacts and ranges are the author's.

`ValidateInteractionSet` says why a set cannot be used, in words: ids, role count, repeated role or contact ids, a role with no clip, non-finite or huge anchors and contacts, a leader that is not a role, a link to a role or contact that does not exist or between a role and itself, a repeated link, a bad weight, a start condition with no limit or min above max, a window outside 0 to 1. `ParseInteractionSet` is strict (unknown fields, wrong types, short point arrays, size limit 1 MiB) and names the field path (`roles[0].anchor.position`); a refused file leaves the output untouched. `FindRole`, `FindContact`, `LeaderOf` are the small lookups the next steps use. `PlanarPose` gained `operator==`.

Tests: 8 (round trip, defaults, leader, validation of sets, links, start conditions, the window, strict parsing with field paths). Limits: whether the clips and contacts exist in the real clips is I3 (`posedrive_pairing_check`); there is no asset kind, loader or library yet (I4); the end condition and interruption are part of I6 and I7.

### 20.14 Step T6 done: the Traversal Editor (2026-12-06, on the user's "go")

The user chose the Traversal Editor first, with its own window and asset type, as a full editor. Three parts.

- `posedrive_traversal_document` (runtime module, no user interface): the open `.aetraversal` with undo and redo, and every edit as one step applied to a copy and checked before it is kept (set id, add/duplicate/remove/move/rename rule, add/set/remove condition, add/remove/rename tag). The last rule, a rule's last condition and its last tag cannot be removed (the file would be invalid). `Problems` lists what is wrong (invalid, repeated rule) and, given a loaded pose database, the tags it does not have, the rules no clip serves and the clips whose requirements contradict their rule. `Test` gives, for numbers, which rules fit with their margin and, for each that does not, the first failing condition in words or the missing number. `CreateStarterTraversalRules` writes a valid new file. 8 tests.
- Engine side: `.aetraversal` is an asset type of the editor (`PoseTraversal`): its own icon in Prism (ground line, block, arc), Content Browser icon, description "Traversal Rules", tint, thumbnail label, "Open Traversal Rules" in the context menu, and the plugin icon name `pose_traversal`.
- `posedrive_traversal_editor` (plugin, ae.ui.v1): own window, registered as an asset type under Animation (create and open). Rules table (rule, when it fits, tags, test result) with menus for rename, add, duplicate, move, remove; a condition dialog (number, from, to; empty is open) that lists the shape and environment numbers; tag add, remove and rename; a Numbers pane (what the rules read, from where, how many rules); a Test pane with a value per number and the ranked result; a Problems pane that can check against any pose database of the project; save, undo, redo and a save-on-close dialog.

Honest limits: the window has not been seen in a running editor (built and unit-tested only, like the Router tabs). No viewport: the obstacle is not drawn, and the test takes numbers typed by hand, not probes of a scene. The condition name is typed; there is no picker yet. Environment, Trajectory, Interaction and Takedown editors still wait for the user's "go".

### 20.15 Step I3 done: posedrive_pairing_check (2026-12-06)

`CheckPairing(set, clips, options)` reads an interaction set together with the clips its roles play (found through a `PairingClipFn`, so tests and the plugin each give their own) and returns one problem per line, each with a kind (`Clip`, `Duration`, `Contact`, `Link`) and the role it is about. It checks: a role's clip exists, animates a skeleton, has a length and can be sampled; every role's clip lasts as long as the leader's within `durationTolerance` (default 0.1 s); every contact lies near a bone segment of its role's skeleton at some moment of the clip (24 samples by default, the two ends included; `contactReach` default 0.35 m); and linked contacts can meet: with every role's anchor put on one place (`PlaceByAnchor` of the identity), two linked contacts are not farther apart than `linkGap` (default 0.6 m). The limits are options, not constants of any animation.

Tests: 5 (a sound pair, missing and static clips and no lookup at all, durations and the tolerance option, a contact off the skeleton, linked contacts that cannot meet). Honest limits: bone places are worked out from positions and rotations (a bone's scale is not applied); the clip's root frame is taken as the skeleton's model space; the anchors themselves are not checked against the skeleton (an anchor is a place the clip is built around and can lie outside the body); whether the contacts meet at the same moment is left to the synchronization steps (I6, I7).

### 20.16 Environment Analysis Editor: audit and steps E1 to E3 done (2026-12-06, on the user's "go")

The user chose the Environment Analysis Editor next, as a full editor in its own window and asset type, like the Traversal Editor. Audit first: the probe distances (`ProbeSettings`) and the shape distances (`ShapeSettings`) are only node settings today, one setting per number, and the node exposes four of the thirteen shape numbers. An editor of them needs a place to store them and a way to try them without a running game, so the work is split:

| Step | Name | What it is |
|---|---|---|
| E1 | `posedrive_environment_profile` | The `.aeenvironment` data: id, probe settings, shape settings (with the face heights) and a test scene of boxes; strict JSON reader and writer, validation, and `EnvironmentLibrary` (by id). **Done.** |
| E2 | `posedrive_environment_scene` | A ray function over the scene's boxes and `MeasureScene`, which runs the node's own `ProbeEnvironment` and `MeasureShape` on it. **Done.** |
| E3 | asset kind 23 and loader | `PoseEnvironment = 23` in the engine (envelope, registry, importer, cooker, SDK header, asset type with tests), the plugin's loader (`ScanEnvironments`) and the node setting `environment.profile`. **Done.** |
| E4 | `posedrive_environment_document` | Editing with undo (settings, boxes), problems, a probe test at a point and heading. **Done.** |
| E5 | `posedrive_environment_editor` | The window: settings, scene boxes, a 3D view of the scene with the rays and the measured numbers, test, problems. **Done.** |

E1: `ProbeSettings` and `ShapeSettings` gained `operator==`. A profile has `probe`, `shape` and `scene`, each optional apart from the id; absent parts keep the defaults. Probe distances keep the limits the node's `probe.*` settings keep (`ValidateProbeSettings`); shape numbers go through `ValidateShapeSettings`; a scene has at most 256 boxes with distinct ids, a size above 0 on each axis and a finite place and turn (yaw about +Y, 0 along +Z, positive toward +X). The reader is strict and names the field (`probe.wallRang`, `scene[0].center`). 5 tests.

E2: the ray function takes the nearest face a ray enters; a ray that starts inside a box reports a hit at distance 0 with a normal against the ray, as the engine's ray cast does (the shape probes rely on it; found by a test that first got this wrong). 5 tests (faces and normals, inside start, turned boxes, the probes measuring a wall, a gap in the floor).

E3: the node reads the nine other shape numbers as settings (`shape.maxWidth`, `shape.step`, `shape.topTolerance`, `shape.landingRange`, `shape.levelTolerance`, `shape.clearanceRange`, `shape.gapDepthRange`, `shape.gapMinimumDrop`, `shape.stepUp`) and `shape.faceHeights` (a comma separated list), all checked by `ValidateShapeSettings`. `NodeSettingsOfProfile` turns a profile into node settings; the graph node prepends them when `environment.profile` is set, so any setting of the node's own wins. A profile the project lacks is refused by Validate and Create. Tests: the asset (5), the loader and the node refusing an unknown profile (loading test), the new settings and the profile expansion.

Honest limits: the profile has no layer mask (that stays a node setting); the test scene is boxes only (no slopes, spheres or meshes), so what it shows is what the probes would measure in a world of boxes, not in the real collision; no editor yet (E4 and E5 next).

### 20.17 Steps E4 and E5 done: the Environment Profile editor (2026-12-06)

E4: `EnvironmentDocument` edits a profile with undo and redo (`SetProbe`, `SetShape`, `AddBox`, `UpdateBox`, `DuplicateBox`, `RemoveBox`), refuses an edit that would make the profile invalid (the old profile stays), lists `Problems()`, and `Measure(position, heading)` runs the node's own probes on the test scene. `Segments()` gives the lines to draw (boxes, character, rays) and `Numbers()` the measured values by name. `CreateStarterEnvironmentProfile` writes a floor, a wall and a step. 6 tests.

E5: the `.aeenvironment` asset type (engine kind 23, icon `pose_environment`, asset table entries, thumbnail map) opens in a window of its own: a distances table (one row per probe and shape number with its meaning, click to change, face heights as a list), a 3D view of the test scene, a boxes table (edit, duplicate, remove, add), the test character (place and facing) with the measured numbers, and the problems. Save, undo and redo in the toolbar and menus; closing asks to save.

Honest limits: not seen in a running editor (built and unit-tested only); boxes only; the view is line wireframes; no mouse placing of the test character yet.

### 20.18 Step I4 done: posedrive_interaction_library and asset kind 24 (2026-12-06)

`InteractionLibrary` keeps the project's interaction sets by id (thread-safe, entries shared, so a search holding one is not disturbed by a replacement; `Set` refuses a set `ValidateInteractionSet` refuses and changes nothing; `All()` gives them ordered by id so a search over them answers the same every time). The engine got `AssetKind::PoseInteraction = 24` (`.aeinteraction`: envelope, registry, importer kind, cooker validation, `pose_interaction_asset` with tests, `AE_ASSET_KIND_POSE_INTERACTION` in the SDK header). The plugin's scan (`ScanInteractions`) loads the files into `LoadedInteractions()` the way it does traversal rules and environment profiles: unchanged files are not read again, a refused file is warned once per stamp, a removed file leaves the library.

Tests: library 4 (find, refusal keeps the good set, replacement while held, ordered All and Remove), asset 5, and the loading test now has a good set and a bad one in the project so the scan runs through both.

Honest limits: nothing reads the sets yet (the search is I5, the hub I8), so the loader is exercised by the scan in the loading test but its effect is not observable until then; the editor asset type and asset-table entry came with I9 (21.15).

### 20.19 Step I5 done: posedrive_interaction_search (2026-12-06)

`MeasurePartner(leader, partner)` gives the four `partner.*` numbers from two planar poses: `distance` (ground metres), `height` (partner above leader), `bearing` (radians from the way the leader faces, 0 straight ahead, positive toward the leader's right, so +X when facing +Z) and `facing` (partner's yaw minus the leader's). A partner on the same spot has bearing 0. `PartnerNumber` reads them by name. `SearchPair(sets, first, second, eitherLeads, graphNumbers)` walks the sets (`InteractionLibrary::All()` gives them in id order) and a set fits when all its start conditions hold; the ranges and margins are those of the traversal rules (the set's conditions are run as one rule through `EvaluateTraversalRules`), `partner.*` come from the measurement and any other name from the graph. With `eitherLeads` the set is also tried with the second character as leader. The result lists the candidates, the most comfortable first (margin, then set id, then the first character leading), who plays the leader's role and the other role, the numbers the graph did not give, the sets left out and a problem when a pose is not finite. A set with no start conditions always fits (infinite margin).

Tests: 7 (the measurement on each side and with a turned leader, reading by name, fit and margin, ordering and ties, leader roles and either leading, graph numbers and missing ones, non-pair sets and bad poses).

Honest limits: a pair is two characters, so a set with another number of roles is listed as skipped, not matched (groups of more are not designed yet); the search does not check that the clips exist (that is `CheckPairing`, I3) and does not know whether the partner is free or already in a pair (that is the hub, I8); no cooldown or preference between candidates beyond the margin.

### 20.20 Step I6 done: posedrive_pair_group (2026-12-06)

A `PairGroup` is one interaction set being played. `PairGroup::Start(set, members, worldAnchor, startTime)` takes who plays each role (`GroupMember`: role, character, clip duration) and refuses, in words, a missing set, a set `ValidateInteractionSet` refuses, a role without a character or given twice, a role the set lacks, a character in two roles, a duration that is not finite and above 0, and a non-finite anchor or time. `AnchorBetween(leader, partner)` is a good world anchor for two characters: their middle, facing from the leader toward the partner (the leader's own facing on one spot); the caller may use any other.

Placement: every role's clip root is put so its own anchor lands on the world anchor (`PlaceByAnchor`, `BasePlacement`). The leader keeps that place. Each follower is then fitted to the leader: the linked contacts (from the set, in the clip root frames, put in the world by the base placements) go through `FitContacts`, and the resulting offset and turn become the follower's correction, `Residual` being what is left (a follower with one link meets it exactly; two links that are further apart on one character than the other leave half the difference at each). `Placement(role, now)` is the base placement moved by that correction as far as the set's correction window has come (`CorrectionWeight` over the role's own progress): nothing before the window, all of it after. Time: `Progress` per role (its own clip), `Elapsed`, `Duration` (the longest clip) and `Finished`.

Tests: 8 (anchor between, refusals, timing and end, anchors landing on the world anchor, follower meets leader and leader stays, window ramp, links between followers, two links with a residual).

Honest limits: contacts are static points in the clip root frame as I2 defines them (not followed through the clip over time), so the correction is one offset and turn, planar plus a height offset, not a per-frame inverse kinematics; only links to the leader are corrected (links between two followers are listed in `Uncorrected`); the end condition is "the longest clip has played" (an earlier end or an interruption is I7); a role whose clip is shorter than the group is reported by `Progress` as 1, and what the character does then is the caller's.

### 20.21 Step I7 done: posedrive_pair_sync (2026-12-06)

`PairSync` wraps a `PairGroup` and decides each frame. The caller reports where each role's clip actually is (`ReportClipTime`) and, only if it wants the pair to break when a character is pushed away, where the character stands (`ReportPose`); `Step(now)` answers with one `RoleDirective` per role: where its clip should be (`clipTime`), how fast to play it (`rate`), whether to move it there instead (`seek`), where the group puts its root (`placement`), and, when the pair ends, `release` with a blend time. The leader's clip is the clock (the pair's own clock when the leader has not reported); the leader is never hurried; a follower that lags is played faster and one that is ahead slower, in proportion to its lag over `catchUpSeconds`, never more than `maxRateChange` either way; one off by more than `jumpLag` seconds is moved to the right time instead of hurried. A role whose clip is shorter than the leader's is held at its own end.

Ending: the group finishing (every clip played) gives `Finished`, released with no blend; `Interrupt(reason)` (caller's reason: a hit, an input, a graph condition), `ReportLost(role)` (the character is gone) and, with `breakDistance` set, a character further than that from where the pair puts it, give `Interrupted` with the reason, released with `exitBlend`. The step that notices the end releases every character once with the clip times they had; later steps give the same state and nothing to do. Bad reports (not finite, a role the group lacks) are ignored.

Tests: 10 (own clock, leader clock and rate limits, stalled leader carries followers, seek beyond the lag, shorter clip held, finishing releases once, interruption with blend, lost character, break distance only when asked, bad reports).

Honest limits: it does not play anything (the hub, I8, starts the clips and applies the directives); the pair's clock is wall time from the start, so a leader that stalls for good ends the pair when the longest clip's time has passed rather than waiting; there is no resume after an interruption and no per-role exit clip (every character blends out to whatever the graph plays next).

### 20.22 Step I8 done: posedrive_interaction_hub (2026-12-06)

`InteractionHub` is the engine-free core of the runtime service (the plugin glue that reads it from graph nodes is Phase 9). It holds the characters (`SetCharacter` with an id and a planar pose, `RemoveCharacter`), the project's `InteractionLibrary`, a `ClipDurationFn` (the host says how long a clip is) and the running pairs. `Request(requester, now, graphNumbers)` looks at every other free character within `searchRadius`, runs `SearchPair` with each (the graph numbers are the requester's, through `CharacterNumberFn`), puts all the fitting options in one order (bigger margin, then nearer, then partner id, then set id) and starts the first one that can start: it takes the clip lengths, puts the world anchor between the two (`AnchorBetween`), starts a `PairGroup` and a `PairSync` and gives the pair an id. An option that cannot start (a clip the host does not know) is left out with a line in `notes` and the next is tried. `Begin(setId, leader, partner, now)` starts a chosen set whatever its conditions say (the caller decides), refusing a missing set, a set that is not two roles, the same character twice, an unknown or busy character.

`Update(now)` steps every pair and returns, in the order they started, a `PairFrame` with the state, the reason and one directive per role. A pair that ended is released in that frame, removed, and its characters are free again after `cooldownSeconds`. `ReportClipTime` and `SetCharacter` (a moved character) are forwarded to the pair, so the leader's clock and the break distance work; `Cancel(character, reason)` and `RemoveCharacter` end the pair at the next frame (a removed character that was in a pair is forgotten when the pair ends). A character in a pair, resting, or not known is never a partner.

Tests: 8 (nearest fitting partner with the pair and anchor, busy or far or not fitting, an unknown clip with its note, graph numbers of the requester, `Begin` and its refusals, a frame and the finish with the cooldown, cancel and removal, a pushed character breaking the pair).

Honest limits: it is a pure core, not yet a service the engine calls (the graph nodes and the plugin's per-frame hook are Phase 9); pairs only (two roles); the partner is chosen by the set margin then distance, with no line-of-sight or reachability check and no preference between candidates of the same margin beyond distance; characters are known by the ids the caller uses, the hub does not look them up in the world.

### 20.23 Phase 8 Takedown: audit and steps K1 and K2 done (2026-12-06)

Audit first. The takedown is two characters acting asymmetrically (one acts, one is acted on), so it is built on what Phase 7 made and is not a second pair system: a row of a takedown set contains an interaction set (`InteractionSet`) for its two roles, and the search, the contact alignment and the flow reuse `SearchPair`, `PairGroup` and `PairSync`. What is new is the data around the pair and the end of it.

The engine has a ragdoll (`Ragdoll3DComponent`: Kinematic, Active, Simulating, BlendingOut, with get-up helpers, and the blueprint ragdoll nodes), but the plugin SDK has no ragdoll service: a plugin cannot start it. The handoff is therefore a directive in the flow's output (`Handoff`: release to the graph, hand to the host's ragdoll with a push, or play another clip) that the host applies; the SDK service that applies it is a Phase 9 item (graph node output), reported there. Nothing here pretends to move a body.

| Step | Name | What it is |
|---|---|---|
| K1 | `posedrive_takedown_set` | The `.aetakedown` data: rows chosen by ranges of `partner.*` numbers (front, rear, side are the author's ranges, never names in code), each a pair of roles, an anchor side, tolerances, and a handoff for each character at the exit and at an interruption; strict JSON reader and writer, validation, `TakedownLibrary`. **Done.** |
| K2 | asset kind 25 and loader | `PoseTakedown = 25` (envelope, registry, importer, cooker, SDK header, `pose_takedown_asset` with tests) and the plugin's scan into `LoadedTakedowns()`. **Done.** |
| K3 | `posedrive_takedown_search` | Which row fits the two characters where they stand (over `SearchPair`; the attacker always leads). **Done (§20.24).** |
| K4 | `posedrive_takedown_contact` | Where the anchor goes, where each character has to stand for the clip, and whether both are within the row's tolerances (over `pair_math` and `PairGroup`). **Done (§20.25).** |
| K5 | `posedrive_takedown_flow` | Approach, play, exit and interruption: the state of one takedown and the handoffs it gives (over `PairSync`). **Done (§20.26).** |
| K6 | `posedrive_takedown_editor` | The Takedown Editor. Done, see 21.14. |

K1: a row has `id`, `attacker` and `victim` (roles of its pair), `pair` (the interaction set body: roles with clip, anchor and contacts, links, start conditions, correction window; its id is the row's and the attacker leads), `anchor` (`between`, `attacker` or `victim`), `tolerance` (`ground` metres, `turn` radians) and two handoff pairs, `exit` and `interrupted`, each with an `attacker` and a `victim` handoff: `kind` (`release`, `ragdoll`, `clip`), the `clip` (exactly when it plays one), `blend` seconds (0 to 10) and a `impulse` push in the character's own frame (only for the ragdoll, finite, within 100 m/s). A fault inside the pair is named from the row down (`rows[0].pair.roles[0].anchor.position`). 5 tests (round trip, defaults, validation, strict parsing and paths, library).

K2: the loader behaves as the others: unchanged files are not read again, a refused file is warned once per stamp, a removed file leaves the library. The loading test puts a good set and an empty one in the project. Asset tests: 5.

Honest limits so far: nothing reads the sets yet (K3 to K5); no editor asset type, icon or asset-table entry (K6, waits for "go"); the ragdoll handoff is only data until the SDK has a service for it.

### 20.24 Step K3 done: posedrive_takedown_search (2026-12-06)

`SearchTakedown(sets, attacker, victim, graphNumbers)` finds the rows that fit. Every row's pair is run through `SearchPair` (Phase 7) with the attacker leading and the victim never allowed to lead (`eitherLeads` off), so the numbers are measured from the attacker's pose to the victim's and the ranges and margins are the interaction ones. A candidate keeps its set alive and names its row (`Row()`); candidates come the most comfortable first, a tie going to the lower row id and then the earlier set; the numbers the graph did not give and a non-finite pose are reported as in the pair search.

Audit finding while writing the tests: with only `partner.bearing` and `partner.facing` (signed) a front row needs two ranges (one each side of pi) and a side row two as well. Two numbers were added to the partner set, which also help every interaction set: `partner.angle` (the size of the bearing, 0 to pi) and `partner.turn` (the size of the facing, 0 to pi). A rear row is then a small angle and a small turn (the victim ahead, facing away), a front row a small angle and a large turn, a side row a large angle, all in one row each. They are derived from the measured numbers (nothing stored), `IsPartnerName` accepts them, and tests of the interaction set and search cover them.

Tests: 5 for the search (front, rear and side by ranges on both sides, back to set and row, margin order with an always-fitting row, the attacker leading with graph numbers, bad poses and no sets) and the two new numbers in the interaction tests.

Honest limits: the rows are tried against the attacker and victim poses only (not against the victim's state: whether it is aware, alive or already in a takedown is the caller's or the flow's decision); no cooldown or preference beyond the margin.

### 20.25 Step K4 done: posedrive_takedown_contact (2026-12-06)

`AlignTakedown(row, attackerPose, victimPose)` says where a row's clips have to start and whether the characters are there. The world anchor is put by the row's `anchor` side (between the two with `AnchorBetween`, on the attacker's pose, or on the victim's); the pair is then started as a `PairGroup` (the placement and the contact correction do not depend on the clips' lengths, so the call uses a duration of 1 s for both) and the result gives `attackerPlace` (the clip root's base placement, the attacker leads and keeps it) and `victimPlace` (where the victim stands once the correction has brought its linked contacts to the attacker's), the gap of each character from its place (`PoseGap`: ground, height, turn), `attackerReady` and `victimReady` against the row's tolerances (the ground tolerance also bounds the height) and `ready` when both are, plus the `contactResidual` left between the linked contacts. A row that is not valid or a pose that is not finite gives no alignment and says why.

`StepToward(from, to, maxGround, maxTurn)` moves a pose toward another by at most that many metres and radians (the turn the short way, the height following the ground fraction) and arrives without overshooting, so the flow can bring a character to its place a little each frame; a non-finite or zero allowance leaves it where it is.

Tests: 6 (ready when standing as authored, not ready when too far or turned, the anchor on each side with each clip's anchor landing on it, the victim brought to meet the attacker's contact with the attacker unmoved, bad row and pose, stepping).

Honest limits: a row anchored between two characters moves its anchor when either moves, so a character that is not ready should be brought to its place with the other one still, and the alignment asked again; the correction is the planar one of the pair group (one offset and turn), not a per-frame fit; whether the place is free of walls or other characters is not checked here.

### 20.26 Step K5 done: posedrive_takedown_flow (2026-12-06)

`TakedownFlow` is one takedown from the chosen row to the moment both characters are let go. `TakedownFlow::Begin(set, row, attacker, victim, clipDuration, now, options)` refuses a missing row, an invalid set, two characters that are not different and clips the host does not know. `Update(now, attackerPose, victimPose)` answers with a `FlowFrame`: the state and, for each character, a `CharacterDirective` with a phase.

Approach: until both characters are within the row's tolerances (`AlignTakedown`, K4), the attacker's directive is `Approach` with `moveTo` (`StepToward` its place, at most `approachSpeed` metres and `approachTurnRate` radians a second) and the victim gets nothing; `approachSeconds` (3 s) is the time allowed, after which it is `Aborted` and both are released. Play: when both are in place the clips begin around the anchor as it is then (a `PairGroup` and `PairSync`); the first frame has `startClip` for both, then each directive gives the clip, where it should be, its rate, whether to move it there and where its root goes, the leader's clip being the clock. End: every clip played gives `Finished` and the row's `exit` handoffs; an interruption (`Interrupt(reason)`), a lost character (`ReportLost`) or a pushed one (with the sync's `breakDistance`) gives `Interrupted` and the row's `interrupted` handoffs; if the clips had not begun, an interruption only lets both go (nothing had been done to the victim). The frame that notices the end hands both characters over once with `Handoff` directives; a ragdoll handoff carries `worldImpulse`, the row's push turned by the victim's facing; later frames give the same state and nothing to do.

Tests: 10 (refusals, the approach a step at a time with the victim left alone, the clips beginning together with the leader as the clock, finishing with the exit handoffs once, interruption to the ragdoll with the push, the push turned by the victim's facing, interruption before the clips, giving up the approach, a lost character, a victim pushed away).

Honest limits: the flow does not start a ragdoll or play a clip (the host applies the directives; the SDK has no ragdoll service, see §20.23); only the attacker is moved in the approach, so a row whose anchor is on the attacker is only reachable when the attacker's own role anchor is the origin (otherwise the place moves with the attacker and the approach times out), and one anchored between moves its place as the attacker comes (it converges, a little at a time); a victim that walks off during the approach moves the target; obstacles on the way are not checked.

Phase 8 is complete but for the Takedown Editor (K6), which waits for the user's "go".

## 21. Phase 9: graph nodes, debugging, record/replay

### 21.1 Audit of the graph seam (2026-12-06)

What `ae.graph.v1` gives a node type: its settings (numbers, bools, text), the graph's parameters (`parameterNumber`, `parameterVector`, read only), a step with what the node is playing now, and one answer, `AeGraphPlayback` (clip guid, time, speed, loop, fade). The host samples the clip, conforms it and plays root motion. What it does not give: outputs (a node cannot write a parameter), the identity of the character the graph drives, any other character, a way to place the root, or a ragdoll service.

Consequence for Phases 7 and 8: the hub (`InteractionHub`) and the flow (`TakedownFlow`) need to see two characters and place them, which a graph node cannot do. What a node can do is play one character's clip when the game tells it to. So Phase 9 is split:

- Feasible now, with no API change: a node per character that plays its role's clip from three graph numbers the game writes from the hub's or the flow's directives (step G1 here, G2 for the takedown).
- Needs an API decision by the user (not done, not invented): the game side that runs the hub and the flow and writes those numbers; placing the root of each character at the directive's place; a ragdoll service in the SDK for the takedown's handoff; and character identity for graphs. Until then the hub and the flow are tested cores that the host or a game's code has to call.

Clip ids: an interaction role names a clip by its name in an animation library (`.aeanimlib`), the same name the editor shows. The node reads the library the node names (`animation.library`, a path from the content root) and takes the guid from it (`ParseClipNames`, now shared with the Pose Database document, which had its own copy).

### 21.2 Step G1 done: posedrive_role_player and the `posedrive.interaction_role` node (2026-12-06)

New names: `posedrive_clip_names` (reads an animation library payload: entries in order, `ClipOfName`; the document's private reader now uses it) and `posedrive_role_player`. The node settings are `interaction.set`, `interaction.role`, `animation.library`, and optionally `interaction.parameters` (the start of the number names, default `interaction`), `interaction.drift` (0.12 s) and `interaction.fade` (0.15 s). The graph numbers are `<parameters>.active` (on from 0.5), `<parameters>.time` (where in the role's clip the pair is, in seconds) and `<parameters>.rate` (0.25 to 4, default 1).

Behaviour: while active, the clip is started (with the fade) where `time` says when something else is playing; when the clip is further than the drift from `time` it is put back with no blend; a changed rate is applied from where the clip is; when the pair is off, or the numbers are missing or not finite, the node carries on and `Explain` says why (no number, not on, in step, drifted, rate). Without `time` the clip starts at 0 and is not corrected. Validation refuses an empty or unknown set, a role the set lacks, a role clip the library lacks, bad number names and out-of-range drift or fade. The node is exercised end to end in the runtime loading test (project interaction set and animation library, taker plays the clip named Walk1).

Tests: 8 role player, 3 clip names, plus the node block in the runtime loading test.

Honest limits: the node does not move the character; something has to write the three numbers from the hub or flow directives, and place the root; one node per role (a pair is two characters, two graphs); a looping or clip-length end is the game's to turn the pair off.

### 21.3 Step G2 done: the `posedrive.takedown_role` node (2026-12-06)

A takedown holds both roles of a row, each with its clip, in one asset; the characters have no animation of their own for it. The node `posedrive.takedown_role` has the settings `takedown.set`, `takedown.row`, `takedown.side` (`attacker` or `victim`), `animation.library`, and optionally `takedown.parameters` (default `takedown`), `takedown.drift` and `takedown.fade`. `ResolveTakedownRole` finds the row's attacker or victim role and the clip it names (by its name in the animation library) and gives a `RolePlayer` (§21.2), so the graph numbers are `takedown.active`, `.time` and `.rate`, written by the game from the flow's directives. A victim's graph therefore needs only this node, not the clip. Validation names a missing set, row or clip, a bad side, bad number names and out-of-range drift or fade.

Tests: 2 for the resolution and refusals, and a block in the runtime loading test (the victim and the attacker each play the clip of their role in the project's takedown set; a row the set lacks is refused).

Honest limits: as §21.2. The node does not start the takedown, move the characters or start the ragdoll handoff; the host has to run `TakedownFlow`, write the numbers into both graphs and place the roots, which needs the SDK extensions flagged in §21.1.

### 21.4 Step S1: the host plays a clip on any character, with no animation of its own (2026-12-06)

The user asked for a takedown whose victim needs no clip, no node and no editor of its own: the attacker's row supplies both clips, and the victim (same humanoid) plays its role clip. A graph node cannot do this (§21.1), so the engine and the SDK were extended, each part tested:

- Engine: `AnimationGraphComponent::hostClip` (`AnimationHostClip`): a clip the host plays on a character over whatever its graph shows, even a bare graph. A request (clip, time, speed, loop, fade) is taken on the next animation step; the clip is mixed in over the fade, advances with the step, can be released over a fade, and reports `atEnd`. Not saved with the component (runtime state). 11 tests (`animation_host_clip_tests.cpp`).
- `ae.character.v1` (`ae_character.h`, capability `ae.character.control`): `isCharacter`, `pose`, `setPose` (position and yaw; a character that has a parent is refused with `AE_ERR_UNSUPPORTED`; the move is a teleport on the scene graph), `playClip`, `releaseClip`, `clipState`. Characters are the entity ids `ae.physics.v1` returns. Bound to the world next to physics.
- `ae.update.v1` (`ae_update.h`, capability `ae.runtime.update`): a per-frame callback with the simulated delta, only while the game simulates; at most 32 per plugin; removed when the plugin unloads; a callback that removes another in the same frame stops it running.
- `ae.commands.v1` (`ae_commands.h`, capability `ae.runtime.commands`): named commands (`plugin.command`, the plugin's own id first) with JSON in and JSON out; the host calls them with `PluginRuntime::InvokePluginCommand(name, json)`. `ae::RegisterCommand` keeps an answer that did not fit the first buffer, so the retry does not run the handler twice.
- `ae_plugin.hpp`: `ae::IsCharacter`, `GetCharacterPose`, `SetCharacterPose`, `PlayCharacterClip`, `ReleaseCharacterClip`, `GetCharacterClipState`, `RegisterUpdate`, `RegisterCommand`.
- Fixture plugin `ae_test_plugin_character` and `plugin_character_service_tests.cpp` (11 tests: services, denial without capability, unbound worlds, update limits and unload, commands incl. large answers and a broken handler).

### 21.5 Step S2: takedown driver, sessions, commands, plugin wiring (2026-12-06)

New names, all engine-free except the last three: `posedrive_takedown_driver` (runs a `TakedownFlow` over a `CharacterWorld`: places the attacker, plays each character's role clip with the row's timing, hands over at the end as the row says; a clip the world refuses is reported once, an unavailable ragdoll falls back to release and is reported), `posedrive_takedown_sessions` (max 16 running, last 32 kept, a character in one takedown at a time; no row named = `SearchTakedown` best fit), `posedrive_takedown_commands` (`start`, `interrupt`, `state`, strict JSON, bounded arguments). In the plugin: `posedrive_character_world` (the `CharacterWorld` over `ae.character.v1`; characters are decimal entity ids), `posedrive_library_clips` (reads an animation library by a project path; refuses absolute paths and `..`), `posedrive_takedown_runtime` (registers `ae.posedrive.takedown.start|interrupt|state` and the update; logs notices; does nothing and says so when the host lacks a service). The plugin now declares `ae.character.control`, `ae.runtime.update`, `ae.runtime.commands`.

Game use: `InvokePluginCommand("ae.posedrive.takedown.start", {"set":"silent","row":"front"?,"attacker":<entity>,"victim":<entity>,"library":"Animations/moves.aeanimlib"})` answers `{"ok":true,"id":N,"row":"front"}`; `state` with the id answers state, finished, reason; `interrupt` ends it as the row's `interrupted` handoff says.

Tests: driver 11, sessions 9, commands 4, and an end-to-end block in the runtime loading test with the real PoseDrive library (commands registered, a start by entity ids, both characters get their clip requested though neither has an animation, the takedown ends and lets go).

Honest limits: (1) the last hop is not built: a blueprint or script node that calls `InvokePluginCommand` is engine-side work the user must decide (the plugin API cannot add blueprint nodes); until then game code in C++ calls it. (2) No ragdoll service in the SDK: a row asking for ragdoll releases to the graph and the state says so (answered in §21.8). (3) `setPose` works on unparented characters only, and a movement system (character controller) may overwrite the pose on its next step, so the game should stop moving the two characters while a takedown runs. (4) Root motion of the clips versus the row's placement per frame: settled in §21.9. (5) The takedown needs the pair to be near the row's start (`Approaching` waits, then aborts after the timeout); the game, not PoseDrive, walks them there.

### 21.6 Step S3: the blueprint/script bridge (2026-12-06)

The last hop of §21.5: gameplay scripts and blueprints can call any plugin command. `ScriptServices::pluginCommand` (filled in `EngineCore::FillScriptServices` from `PluginRuntime::InvokePluginCommand`; empty means no plugin commands, and calls fail closed). Script functions: `plugin.call(name, json) -> bool` (the name is 1 to 96 bytes and the arguments at most 16 KiB, else it is refused before reaching the plugin), `plugin.answer()`, `plugin.error()`, and `plugin.answer_int/answer_float/answer_text(key)` which read a top-level member of the last answer (0 or empty when absent, of another type, or when the answer is not JSON). Blueprint nodes in the new category "Plugins": Call Plugin Command (Command, Arguments in; Ok, Answer, Error out), Answer Int, Answer Float, Answer Text. A takedown is started from a graph with Call Plugin Command "ae.posedrive.takedown.start" and `{"set":"silent","attacker":<entity>,"victim":<entity>,"library":"Animations/moves.aeanimlib"}`, and its id read with Answer Int "id".

Tests: 2 in `blueprint_execution_tests.cpp` (a real node graph calls a command and reads id and row; fail-closed cases, bounds, defaults).

Honest limits: the command name and the JSON are typed by the author (no PoseDrive-specific node: the plugin API cannot add blueprint nodes, `blueprint_plugin_api.h` is in-process C++ only); entities are passed as the packed ids the engine uses, which a blueprint has to get from its own object references (done in §21.7); the engine wiring of the lambda is not covered by a test of its own.

### 21.7 Step S4: Object to entity id (2026-12-06)

`object.entity_id(object) -> int` and the node "Get Entity Id" (category Objects): the number plugins name an entity by, `(generation << 32) | index`, the same as `ae.character.v1` and `ae.physics.v1`; -1 for no object. With it a graph builds the start arguments: Append String pieces around `str(id)` of "Get Entity Id" of Self and of the victim object, then Call Plugin Command. Test: `AnObjectsEntityIdIsTheNumberPluginsNameItBy`.

### 21.8 Step S5: `ae.ragdoll.v1` and the takedown's ragdoll handoff (2026-12-06)

`ae_ragdoll.h` (capability `ae.ragdoll.control`): `hasRagdoll`, `activate` (limp or powered, with an extra velocity of at most 100 m/s), `recover` (stand back up), `release` (the animation takes the skeleton at once), `state` (active, at rest). A character's ragdoll is the Ragdoll3D on it or the first below it, found the way the script host finds it. Bound with the characters (`BindCharacters`). SDK wrappers: `ae::HasRagdoll`, `ActivateRagdoll`, `RecoverRagdoll`, `ReleaseRagdoll`. PoseDrive's `AeCharacterWorld::CanRagdoll` is now true when the host has the service, and `Ragdoll` hands the victim over with the row's push (rotated into the world by the driver) and the plugin declares the capability. A character with no ragdoll still falls back to release and is reported in `ragdollUnavailable`.

Tests: 5 in `plugin_ragdoll_service_tests.cpp` (finding the ragdoll, refusals, fall, recover and release, a body that cannot simulate, an unbound world) and an end-to-end block in the runtime loading test: a row whose exit gives the victim to the ragdoll leaves the victim's Ragdoll3D simulating.

Honest limits: the row's `blend` of the ragdoll handoff is not used (the ragdoll component's own settings decide how it blends in); the ragdoll's start does not read the clip's last pose beyond what the engine's `ActivateRagdoll` inherits from the previous animated frames.

### 21.9 Step S6: a host clip never moves the object (2026-12-06)

Audit of the real animation step (`StepSkeletalAnimationGraph`, which the host clip tests already run, not a fake): with a character's mixer set to take root motion into the object (`ApplyToTarget`), a host clip handed its travel up to the object while the takedown driver also places the roots, so the characters would have moved twice. Fixed in `Evaluator::ApplyHostClip`: the host clip's own root motion is zeroed before the mix, so the graph's root motion fades out as the host clip takes over and the clip adds none; the host (the driver) is the only thing that places the characters. With the mixer on `Off` or `InPlace` nothing changes (the pose is the clip's as authored, in place or not). Test: `TheHostClipNeverMovesTheObjectWithItsOwnRootMotion` (fails without the fix: 0.1 m of travel per step).

Honest limits: a clip authored with its travel baked into the root bone and a mixer on `Off` still shows the body moving away from the object, as any clip does; the row's anchors assume the clip's root starts at the anchor.


### 21.10 Step S7: takedown recording, replay and explain (Phase 9) (2026-12-06)

Audit: a takedown that goes wrong in a game left nothing to look at (the sessions kept only the end state), and a fix could not be checked against the run that failed. Added, engine-free like the rest of the takedown stack:

- `RecordingWorld` (`posedrive_takedown_recorder.h and posedrive_interaction_recorder.cpp`) stands between the driver and the real `CharacterWorld`, passes every call through and keeps it with its answer (poses read, places, clips played and released, clip time, ragdoll). `RecordClipDurations` keeps each clip length the flow asked. The sessions add the frames (`Tick`, the delta) and the game's interruptions. Bounded: 8000 calls, then `truncated` is set and the rest is dropped; a recording is kept with each session's result (last 32).
- `TakedownRecording` (`posedrive_takedown_recording.h and posedrive_interaction_recording.cpp`): the data plus strict JSON (`WriteTakedownRecordingJson`, `ParseTakedownRecording`): schemaVersion 1, unknown fields, unknown calls, wrong member counts, non-finite numbers and oversized text are errors and leave the output untouched.
- `ReplayTakedown` (`posedrive_takedown_replay.h and posedrive_interaction_replay.cpp`) runs the real driver against a world made of the recording's own answers; each call the driver makes must be the next one recorded (places and clips within 1 mm / 1 ms). The first one that is not is the `divergence`, with its event index: a bug seen in a game becomes a test that fails until the code is fixed. A recording that was truncated, or whose row is gone from the set, is refused with the reason.
- `ExplainTakedown`: the recording as lines (what was asked, then each frame's orders, a refusal marked "the world refused", the totals), capped at 200 lines.
- Commands `ae.posedrive.takedown.recording` (the recording as JSON, refused above 900 KiB) and `.explain` (the lines), both by session id. `SessionDependencies::record` (default on) turns recording off.

Tests: 9 in `posedrive_interaction_replay_tests.cpp` (a full run and an interrupted one replay to the same calls and end; changed anchor data, a changed clip and an extra recorded call are each found; unreplayable recordings refused; the bound; recording off; the JSON round trip, replay of the parsed text and ten strict-parse refusals; explain; the two commands).

Honest limits: the replay checks the driver's calls, not the engine (a fake world answers from the recording, so engine-side causes such as `setPose` overwritten by a movement system show up as the recorded answers, not as a divergence); the sets must be the ones the game had (a changed set is reported as a divergence, which is the point, but the old set is not stored in the recording); there is no editor view of the explain lines yet (editors wait for the user's go).

### 21.11 Step S8: fuzzing of the loader and the JSON entry points (Phase 10) (2026-12-06)

Audit: `cargo fuzz` is not installed here (no network to add it), so the fuzzing is a deterministic mutation harness inside `AETests` (`posedrive_fuzz_tests.cpp`): the same inputs on every run and every platform (seeded xorshift), no new toolchain, run by the normal gate.

- Cooked database (`PoseDatabase::FromImage`, which goes through the Rust `pd_database_validate`): every byte of a valid image set three ways (0x00, 0xFF, high bit flipped), every shorter length, an image with a tail, 6000 seeded bursts of up to 8 changed bytes, 2000 buffers of random bytes. An accepted image is then read through its whole public surface (samples, rows, dimensions, clips, raw rows, a search); a refused one leaves nothing loaded.
- Recording JSON: 3000 seeded cuts, character changes and deletions of a real recording's text; whatever parses is replayed and explained.
- Takedown commands: 6000 mutated or cut argument texts over all five commands and unknown names; every answer is one JSON object with `ok`.

Result: no crash, no hang, no read outside the data; 4 tests, about 3 s. No defect was found, so no code changed.

Honest limits: this is mutation of valid inputs, not coverage-guided; the memory checks need the sanitizer build (the tests are the corpus for it); the FFI entry points other than validate/read/search (`pd_database_build`, `pd_extract_clip`, index build) are reached only with the builder's own inputs. CI benchmark gates, the Windows/Android pass and the docs pass of Phase 10 are still open.

### 21.12 Step S9: the search benchmark gate (Phase 10) (2026-12-06)

Audit: the benchmark (`posedrive_search_benchmark.cpp`) printed a table and nothing compared it with anything, so a slower kernel or a pruning regression would not have been noticed. Added `Benchmarks/check_benchmark_gate.py`, `search_baseline.json` (40 cases from a Release run of this machine, 10k and 100k samples) and `test_check_benchmark_gate.py` (17 tests). Rules (also in `Benchmarks.md`): exact rows evaluated and image size (no noise), relative AVX2-over-scalar and VP-tree-over-scan inside one report (the machine cancels), and wide absolute limits on p50, p99, load time and call overhead. Exit codes 0/1/2, Markdown summary for a job summary, `--update` to record a new baseline.

What the measurement taught: the first design gated p99 at 3x and the AVX2 scan at 0.85 x scalar; a second run on the same shared machine failed both with no code change (a 4x tail spike on one kd-tree case, and an f32 64-dim scan that is memory bound and only 8 % faster that time). The gate now uses p50 for latency, a wide tail rule, and "just faster" for f32 rows (narrow rows must win by 2x). Two runs of the final rules both pass.

Honest limits: the gate is a script, not yet a CI job (the workflow needs a Release build of the plugin tests, about 15 minutes cold here; adding it blind to `ci.yml` was left out because it could not be run); the baseline is one machine class, a different class needs `--update`; 1M-sample cases and real-clip timings are not gated; memory is gated only as image size, not as process memory. The Windows/Android platform pass and the documentation pass of Phase 10 are still open.

### 21.13 Step S10: platform audit and documentation pass (Phase 10) (2026-12-06)

Platform audit, what this container can and cannot show:

- Linux x86-64: built and tested every step (Debug and, for the gate, Release). The Rust crate's 50 tests pass (`cargo test`).
- AArch64: the `aarch64-unknown-linux-gnu` standard library is installed, so `cargo check --tests --target aarch64-unknown-linux-gnu` was run for the core and for the plugin's static library: both compile, NEON kernels included. They were not executed (no emulator here), so the NEON kernels' equivalence with the scalar kernel is untested on hardware. Every x86-only block is behind `cfg(target_arch)` with a scalar fallback (`sqrt_f32`, kernel choice, the distance dispatch).
- Windows and Android: the Rust standard library for those targets is not installed and there is no network, so nothing could be built or run. A grep of the C++ and Rust sources for platform-specific calls (POSIX headers, `aligned_alloc`, `M_PI`, `mmap`, `__builtin`, `ssize_t`, hard-coded separators) found none; aligned storage uses C++17 aligned `new`.
- `<name>.plugin` names libraries for linux and windows only. An `android` entry was deliberately not added: whether a plugin library can be loaded from an Android package is not something this audit could check, and an entry would claim it. On Android the plugin manager reports "<name>.plugin names no library for android", which is the truth today.

Documentation: the plugin README was 20 lines about the folder layout. It now says what PoseDrive does, how a game starts a takedown (the five commands with their arguments and answers, the Blueprint and script route, entity ids), how to debug one (recording, explain, replay), the tests and gates, and the platform state above.

Phase 10 is done as far as this machine allows: fuzzing (21.11) and the benchmark gate (21.12) are in; what is open is exactly what needs other machines: a Windows build, an Android package, NEON on hardware, and the gate as a CI job on a runner that has a Release build.

### 21.14 Step K6: the Takedown Editor (2026-12-07)

The user said "go" with the Takedown Editor chosen first and one editor finished per run. Built the same way as the Traversal Rules editor, in two layers:

- `posedrive_takedown_document` (Runtime module, no UI): the open `.aetakedown`, every edit as one undo step applied to a copy and checked with `ValidateTakedownSet` before it is kept (a refusal says why and changes nothing), starter creation (`CreateStarterTakedownSet`, kind 25), `Problems` (invalid set, a row repeating the start conditions of an earlier one, clips the rows or handoffs name that a chosen animation library lacks) and `Test` (which rows fit where two characters stand, why the others do not in words such as "partner.distance is 9, needs 0 to 2.5", and whether both are in place to start). 9 tests in `posedrive_legacy_interaction_document_tests.cpp`.
- `posedrive_takedown_editor` (Library module, widgets of ae.ui.v1): a rows table (row, where the pair stands, tolerance, start conditions, the two clips, what each does at the end and when interrupted, the test verdict), a test pane (attacker and victim x, z, yaw, plus a field for every non-partner number a condition reads), and a problems pane with an animation library to check clip names against. Clip cells offer the library's clips when one is chosen. Dirty and close handling, undo and redo, menus as in the other editors. Registered as the "Takedown" asset type (`.aetakedown`, + Add under Animation) in `posedrive_editor.cpp`; an editor plugin test loads the real library and checks the type, the created file (envelope kind 25, parsed by the engine's own `ParseTakedownSet`) and that the type goes away on unload.

Honest limits: the role ids, the contacts, the contact links and the correction window of a row are not editable in the UI (the starter's values stay; the data and the runtime support them); the starter's clip names `takedown_attacker` and `takedown_victim` are placeholders the author must replace, and the Problems pane says so once a library is chosen; the asset has no icon of its own (it shows the router's, the icon set is the engine's); window layout was not looked at on a screen, only built and the registration exercised (no display in this container); yaw values are radians, not degrees.

Preview viewport (2026-12-07, after the user's finding that K6 had none): the editor now has a Preview pane (ae.viewport.v1: bones drawn in a view of its own). It draws, for the selected row, the two characters' clips played together from where `AlignTakedown` puts them (attacker orange, victim blue; the clip's root at the start is the origin and the character stands on the place), a ring of the row's ground tolerance around each place (amber while the character is outside it, green once within), arrows for the facings, crosses where the two stand now and at the anchor, play/pause, a scrubber and a clock. The victim is moved with three sliders (distance, bearing from the attacker's facing, facing); the verdict column and the fit line update at once. Clips are read from the animation library chosen under Problems (`ReadLibraryClipNames`, `LoadPoseClip`, `SamplePose`).

Found by running the real editor (Xvfb, Mesa software GL, input through XTEST, one screenshot): the editor's asset table had no item type for `.aetakedown`, so a Takedown asset could be created from + Add but not opened (double-click did nothing). Added `ItemType::PoseTakedown` (open handler, Open menu entry, label, tint, thumbnail type) in EditorCore. Seen working in that run: the Add menu entry, creation, opening in its own window, the table, the test fit line, the preview with rings and markers, and the victim moving when the sliders move.

Honest limits of the preview: no animation library with skeletal clips exists in this container, so the playing skeletons were not seen; that part reuses the Pose Database preview's sampling and is checked by reading the code only. The camera starts further back than intended (the framing call has no visible effect; scroll to zoom). The drag is by sliders, not by dragging a character in the view (the viewport service has no picking). The Test pane's slider readouts are cut off at the pane's right edge at the default width.

Clip slots (2026-12-07, after the user asked where the attacker's and the victim's animations go): the Preview pane now has the Animation library dropdown and two dropdowns, Attacker clip and Victim clip, for the selected row; picking a clip sets it in the row and plays it in the view at once. The library is chosen by itself when the project has only one; with none, the note says to create one (+ Add > Animation) and put the clips in it. The table cells still work. Seen in the real editor (Xvfb): the library chosen by itself and the two dropdowns shown; the clip lists themselves were not seen with clips in them, since the only library there was empty.

### 21.15 Step I9: the Interaction Editor (2026-12-07)

`.aeinteraction` assets open in a window of their own (asset type "Interaction", group Animation, asset-table entry with open menu, thumbnail label and double-click open, like the Takedown).

- `posedrive_interaction_document` (Runtime): the engine-free document. Every edit works on a copy, is validated, is a no-op when nothing changes, undo is capped at 200. Edits: id, leader, roles (add, rename, remove with their links, clip, anchor), contacts (add, edit, remove; links follow renames), links, start conditions, correction window. `Problems` finds invalid sets, clips missing from the chosen library, and followers with no link to the leader. `Test` runs the real pair search for two standing poses and, when it fits, places every role with `PairGroup`. 11 tests.
- `posedrive_interaction_editor` (Library): roles table, start conditions, links, correction row, Preview (library and a clip dropdown per role, all clips played together at the group's placements, one colour per role, crosses for base placements, anchor cross), Test (leader numbers, partner distance/bearing/facing, graph numbers), Problems.
- Plugin test: the type registers, creates a starter set the engine reads (kind 24, two roles) and goes with the plugin.

Honest limits: no skeletal clips in this container, so the colour skeletons were not seen moving; sets with more than two roles can be authored and previewed, but the pair search never matches them (the test says so); anchors and contacts are typed in dialogs, not dragged in the viewport; slider drag is not picked in the viewport; yaw is in radians; the pose-router icon is reused.

### 21.16 Slots for the role nodes: a plugin's graph node can be added and set in the editor (2026-12-07)

Audit: the Animation Graph editor could not add an External node at all (it was not in the palette), and it had no inspector for one, so `posedrive.takedown_role` and `posedrive.interaction_role` could only be made by writing the file by hand, with every setting typed as free text. Both are fixed in the engine, not only in PoseDrive.

- `ae.graph.v1`: `AeGraphNodeType::describe` (optional, read only when `structSize` covers it) answers the settings an author can set, one tab-separated line each (kind number/bool/text/choice, name, label, tooltip, range, step, defaults, choices). The SDK has `ae::GraphField` and `GraphNodeType::Fields(node)`; the choices may depend on the node's own settings. Engine side: `AnimationExternalField`, `IAnimationExternalNodeType::Fields`, `ParseAnimationExternalFields`, `DescribeAnimationExternalNode`, `InitializeAnimationExternalNode`, `SetAnimationExternalSetting`, `AnimationExternalNodes().Names()`.
- Editor: the graph palette has a "Plugins" category with every registered type that describes its settings; a new node holds every setting at its default. The node shows a control per setting (choice list, number, switch, text), a line with what is wrong with the settings, and any setting the file holds that the type does not describe, so nothing is hidden.
- PoseDrive: `takedown_role` shows one slot, Takedown (the project's takedowns; see §21.17, which replaced the first Row/Side/library version); `interaction_role` shows Interaction, Role, library, numbers, drift, fade.
- Tests: field parsing (good and bad lines), setting and reading (range, limit, kinds), a described type end to end, the fixture plugin through the ABI (choices that follow the node, a gone plugin describes nothing), and the real project test (choices of the takedown, row, interaction and role).

Honest limits: `posedrive.pose_search` and `posedrive.traversal_search` describe no settings yet (about fifty), so they are not offered in the palette; a graph that holds one shows its settings as plain controls and can edit them, but cannot add new ones. A choice is a list of names, not a drag-and-drop slot for the asset. Seen once in the real editor in a virtual display: the node and its rows; the choice lists were not opened. The slot reads the project's built-in scan, so a takedown just created shows after the next project scan.

### 21.17 One slot on the takedown node, the library inside the .aetakedown, plain node names (2026-12-07)

Audit: the first takedown node (§21.16) asked for Takedown, Row, Side and Animation library although the takedown already holds its rows and roles. The user asked for only the `.aetakedown` slot, and for node names without the plugin's name.

- `.aetakedown` now holds an optional `library` (a project path to a `.aeanimlib`; `LibraryPathProblem`: at most 260 bytes, no control characters, not absolute, no `..`, ends `.aeanimlib`). It is written only when set, validated on load and save, and set in the Takedown Editor (Preview library combo, one undo step, `TakedownDocument::SetLibrary`).
- The `takedown_role` node has one setting, `takedown.set`. The clips are read from the takedown's own library; row and side are not settings: the graph holds `<numbers>.row` (place in the set, from 0; optional when the set has one row) and `<numbers>.side` (0 attacker, 1 victim), and the node picks the role clip each step (`PickTakedownClip`). Validation (`ValidateTakedownNode`) says: no takedown chosen, not in the project, no library, a clip not in the library.
- `ae.posedrive.takedown.start`: `library` is optional now; it falls back to the takedown's own.
- Node names: the editor shows `AnimationExternalDisplayName` ("Takedown Role", "Interaction Role"), with no plugin prefix; the full type name is used only when two types would show the same name.
- Tests: set JSON round trip and path refusals, document undo/save, role picking (side, row, one-row default, out of range, missing numbers), node validation, the command without `library`, node fields, display names.

Honest limits: the game or a script must write `takedown.active/.time/.rate/.row/.side` for the node path; the start command path plays clips without the node. `interaction_role` still shows Role and library (the interaction set has no library yet). `pose_search` and `traversal_search` are still not described. The new node look was not re-screenshotted.

### 21.18 The interaction node gets the same single slot (2026-12-07)

Audit: `interaction_role` still showed Role and Animation library, unlike `takedown_role` (§21.17).

- `.aeinteraction` holds an optional `library` (same rules, `LibraryPathProblem` moved to `posedrive_interaction_set` since the takedown uses the interaction set); set in the Interaction Editor's Preview library combo (one undo step, `InteractionDocument::SetLibrary`, saved with the file, undo/redo keep the combo in step). The editor no longer picks the only library by itself.
- The node has one setting, `interaction.set`. The role a character plays is the graph number `<numbers>.role` (place in the set, from 0), picked each step (`PickInteractionClip`); `ValidateInteractionNode` says: none chosen, not in the project, no library, a clip not in the library.
- Tests: set JSON and path refusals, document undo/save, role picking, node validation, the node through the project loader.

Honest limits: a graph file saved before this with `interaction.role` / `animation.library` shows them as plain unknown settings and they are ignored; the game must write `interaction.role` too. `pose_search` and `traversal_search` are still not described, so they have no slots in the palette. Not re-screenshotted.

### 21.19 Slots for the Pose Search and Traversal Search nodes (2026-12-07, on the user's "go")

Audit: both nodes took about fifty settings that could only be typed by hand in a graph file, so they were not offered in the palette (§21.16). Done:

- `posedrive_pose_search_fields` (one `.h`, one `.cpp`): the 38 settings an author usually sets, with label, tooltip, kind, range, step and default: where the poses come from (database, router, hold), how it searches, tags, cache, predict, path, movement, probe position and heading, history, traversal rules and request, environment profile. The databases, routers, traversal rules and environment profiles are choices from the project (`Ids()` added to the four libraries).
- Empty text now means "not used" for the settings that name a graph parameter or an asset (before, an empty one was an error), so a new node can hold every setting without being wrong; the node is then only missing its database, which it says.
- The probe and obstacle-shape distances are not listed: an environment profile gives them, and one written by hand still shows as a plain setting. `bind.<channel>` and `category.<id>` are made by the author as needed; 38 fields leave 26 of the node's 64 settings for them.
- Tests: a guard that every offered setting is accepted by the node at its default, minimum and maximum and refused just outside (so the list cannot drift from the node's rules); a node holding every offered setting at its default plays exactly like one holding none (40 steps); the choices from the project and a new node (needs its database; with it, valid) for both node types; `Ids()` of the libraries.

Honest limits: the names of graph parameters are typed text (the plugin cannot list a graph's parameters); `probe.layerMask`, the probe and shape numbers and the clip-level settings stay hand-written or come from an environment profile; the traversal node is valid only once its rules and probe position are set, as before. Labels were shortened to at most 17 characters (units moved into the tooltips) and the External node's label column widened from 104 to 120 px so none is cut; this was reasoned from the layout code, not seen in the real editor (the screenshot attempt did not reach the graph canvas).

### 21.20 Mirror and time-warp copies in the Pose Database editor (2026-12-07, on the user's "go")

The settings the build request already had are now in the asset, the document and the editor. Engine asset (`pose_database_asset`): per clip rule `mirrored` and `timeWarps` (at most 4, finite, 0.25 to 4), per database `mirror.axis` (x or z) and `mirror.pairs` (at most 256, named), all optional so old files load unchanged and are saved without the keys when default. Plugin document: `SetClipMirrored`, `SetClipTimeWarps`, `SetMirror` (one undo step each; refusals return the reason), `TimeWarpsProblem`, `MirrorProblem`, `BuiltClipCount`; `PrepareBuild` fills `addMirrored`/`timeWarps` and the pairs, and fails with `NoMirrorPairs` when a mirrored clip has no pairs. Editor: a Copies column, "Mirror on/off" and "Speeds..." buttons plus the same in the clip menu, a Mirror section (axis combo, pairs as `Left=Right, ...`) and "N with copies" in the statistics; refused text (bad pair, bad speed) is shown in the status line and the field put back. Tests: asset round trip/bounds, document keep/check/undo/save, request content, and a real Rust build that yields the expected clip count (2 mirrored, 2 at speed 2). Honest limits: the graph playback still has no mirror flag, so the node never picks a mirrored copy; paired joints must share one local-axis convention; the new controls were compiled and unit-tested but not screenshotted in a running editor.

### 21.21 Trajectory view in the Pose Database editor (2026-12-07, on the user's "go")

A "Trajectory" checkbox next to the preview clock draws, around the previewed pose, the root's ground position at the offsets of every `TrajectoryPosition` channel of the schema (each offset once, in time order): blue before the pose, orange after, a cross per point and a line through them, relative to the root now. It is what the database stores for that pose, so a wrong offset list is visible at once. Honest limits: it shows the clip's own root path, not the predictor's output or a path-follow target; `TrajectoryFacing` is not drawn (no facing arrow yet); there is no unit test (it is drawing code, built into AEditor) and it was not screenshotted in a running editor. Still open: the Movement tab clip-requirement badge.

### 21.22 Clip requirements in the Pose Database editor (2026-12-07, on the user's "go")

The clips table has a Needs column (the clip's requirements, e.g. `env.wallDistance=0.2..1.0`), and a "Needs..." button and menu entry edit them for every picked clip: comma-separated, each checked with `ParseRequirement` (the reason is shown in the status line, nothing is applied on a bad one), at most `kMaximumRuleRequirements`, empty means "anywhere", one undo step through `SetClipRequirements` (already tested in the document). The Movement tab's test strip already reads these numbers and counts the clips they refuse. Honest limits: one text field, not a per-requirement list with range sliders; no unit test for the dialog (editor code, built into AEditor); not screenshotted in a running editor.

### 21.23 Windows link of the plugin library (2026-12-07)

The Windows release job failed at "Linking plugin PoseDriveLibrary": the plugin link added `-ldl`, which does not exist on that platform. `link_plugin_library` now links the libraries the Rust standard library of the windows-gnu target reports (`rustc --print native-static-libs`: kernel32, ntdll, userenv, ws2_32, dbghelp) instead of `-ldl`. Honest limit: checked by reading the reported list for the pinned toolchain 1.97.0 here (Linux host, windows-gnu std installed), not by a Windows link; the Windows CI job is the proof.


### 21.24 Android plugin build and descriptor migration (2026-12-09)

PoseDrive now uses the Afterlight `.plugin` JSON descriptor. AEBT, PluginManager and the package builder prefer `.plugin` while retaining `<name>.plugin` as a legacy fallback; AEBT ships only the preferred descriptor for a plugin folder. Newly created plugins use `.plugin`.

The Android editor target is a `Program`, not an `Editor` target. AEBT previously selected standalone plugin modules only for `Editor` and `Test`, which excluded `AEditorAndroid`. The target selection now explicitly includes the in-process Android editor, so its plugin modules and Rust static libraries are built for the selected ABI. The existing Android CI matrix builds `AEditorAndroid` for `arm64-v8a` and `x86_64`; Android packaging now reads the `.plugin` descriptor and rejects a missing or wrong-ABI plugin shared library.

PoseDrive declares `libPoseDriveLibrary.so` for Android and is disabled by default (`enabledByDefault: false`). The plugin package test covers both Android ELF machine types and legacy descriptor discovery.

Honest limit: CI build and package verification prove that the two ABI-specific shared libraries are built and packaged with the matching ELF machine. They do not prove runtime `dlopen` and plugin initialization on a physical Android device. Real-device validation remains outstanding.


### 21.25 Consolidate Traversal Search into Pose Search (2026-12-10)

The graph no longer registers a second `posedrive.traversal_search` node. Traversal-only behavior is now exposed as the `traversal.only` switch on the main `posedrive.pose_search` node; traversal rules, environment probes, request gating and candidate filtering remain in the existing Pose Search runtime. The old node identifier was removed from the public PoseDrive runtime header and graph registration now creates one search node type.

Scene deserialization migrates saved nodes of type `posedrive.traversal_search` to `posedrive.pose_search` and forces `traversal.only=true`, preserving their prior behavior when old projects are opened. Tests were updated to assert one registered search node, expose the traversal switch, and cover legacy scene migration.

**Verification limit:** the commits are on `fix/posedrive-android-mobile-support`, but no GitHub Actions run is available for the current head yet. This change is not marked build-verified until PoseDrive tests, scene serializer tests and platform builds pass. The dedicated Pose Search Editor, standalone reusable Schema asset/editor, and moving the Movement workspace out of the Pose Database editor are still open implementation work.


### 21.26 Standalone reusable Pose Schema asset (2026-12-10)

Pose schemas now have a standalone `.aesc` envelope asset (global asset kind 26). `PoseSchemaDocument` owns open/save, validation and bounded undo/redo; the schema payload is versioned as `ae-pose-schema-v1`. The editor registers `.aesc` under Animation and provides a dedicated Schema window for schema settings, feature channels and channel groups.

Pose Database files can reference a schema by asset GUID. On open, the document resolves and validates that asset; legacy databases with embedded `schemaJson` remain readable. Linking a standalone schema clears the embedded copy. Editing from the legacy database schema inspector forks the linked schema into an embedded copy rather than modifying a shared asset unexpectedly.

The engine asset extension registry and cooker recognize `.aesc`; the cooker validates the versioned envelope payload shape before including it in runtime content. Tests cover schema document persistence/undo, invalid schema refusal, database schema references, legacy embedded compatibility, plugin asset registration and asset extension/cooker classification.

**Verification limit:** code is committed to `fix/posedrive-android-mobile-support`, but no Actions run or combined status is available for the current commits. This work is not build-verified until the PoseDrive and Asset test targets and Windows/Linux/Android builds pass.


### 21.27 Dedicated Pose Search workspace and Movement ownership (2026-12-10)

A standalone Pose Search window can now be opened from a Pose Database editor. It opens the same saved database document in its own workspace and viewport, lists the database's animation clips and authored tags, previews/scrubs the selected animation, highlights schema-read joints, and hosts the Movement categories and test panel. The Movement pane is no longer built into the Pose Database editor; its category data remains serialized in the database document and is edited through the Pose Search workspace.

The Pose Database editor retains its clip-authoring, schema compatibility, build and database-inspection responsibilities. Its toolbar saves pending database edits before opening the Pose Search workspace, preventing the preview window from silently loading stale on-disk content.

**Current scope:** this workspace previews database clips and exposes movement/tag inspection. Router-backed source selection and actual live query/candidate-cost debugging remain the next Pose Search integration work. No CI run is available for this commit yet.


### 21.28 Router-to-Pose-Search handoff (2026-12-10)

The Router Editor now has a **Preview Winner** action. It evaluates the current router test inputs, resolves the winning database id against project `.aeposedb` assets, and opens that database in the dedicated Pose Search workspace. Missing routes and unresolved database ids are reported in the Router status line. This keeps route evaluation in `RouterDocument` and animation preview/search authoring in Pose Search rather than duplicating router rules.

The handoff previews the database selected by the current Router Editor test; it does not yet live-bind Pose Search to changing graph runtime parameters. That runtime/debugger integration remains open.


### 21.29 Trajectory facing preview arrows (2026-12-10)

The Pose Database preview now reads both `TrajectoryPosition` and `TrajectoryFacing` channel offsets. Position channels continue to draw the sampled root path and point markers. Facing channels sample the preview skeleton's root world rotation, rotate the schema's authored forward axis, and draw a distinct directional arrow at each corresponding future or past root position. Facing-only schemas are supported; missing root joints or unusable planar directions are skipped without breaking the preview.

**Verification limit:** this is an editor visualization change only. The source and SDK API were inspected, but no compiler, editor session, or automated test run was available for this commit. Confirm arrow orientation and visibility in the running editor, then run AETests/AEditor and platform builds.


### 21.30 Unify paired takedowns under Interaction (design approved by owner, 2026-12-10)

**Decision:** Takedown is not a second product/system. It is a directed, two-role interaction. The public system name, authoring surface, runtime session model, graph-facing values and plugin command namespace must be **Interaction**. Do not add more Takedown-only editor features.

**Source audit:** this is a real consolidation, not a label-only rename. `InteractionSet` already owns roles, per-role clips/anchors/contacts, contact links, start conditions and a correction window. `TakedownRow` currently embeds an `InteractionSet` and adds directed actor/target roles, anchor side, approach tolerances, completion handoffs and interruption handoffs. `InteractionHub`/ `PairSync` already manage partner selection, synchronized pair timing and pair lifecycle, while `TakedownFlow`/ `TakedownDriver`/ `TakedownSessions` implement a separate approach/play/handoff lifecycle. The current `.aetakedown` asset and Takedown Editor are therefore duplicate authoring/runtime shells around shared interaction data.

**Target design:**
1. Make one versioned `.aeinteraction` asset capable of representing a normal interaction or a directed interaction with multiple selectable variants. A variant owns its id, start conditions, roles, contact links, correction window and optional directed-execution profile. Preserve the current single-set shape as a compatible one-variant representation during schema migration.
2. Keep roles, clips, anchors, contacts and links as the shared core. The optional directed-execution profile names the acting and receiving roles, approach anchor policy and tolerances, approach timeout/speed/turn rate, and per-role completion/interruption handoffs (release, follow-up clip or ragdoll impulse). These are generic interaction execution properties; do not expose Takedown terminology in new APIs or UI.
3. Consolidate execution behind one Interaction runtime/session driver. It must reuse `InteractionHub`, `PairGroup` and `PairSync` for partner ownership and synchronized playback, and add the optional approach/handoff stages without maintaining a second pair clock or character registry.
4. Consolidate authoring into the Interaction Editor. It must edit variants and all role/contact/link/correction/approach/handoff data, preview both roles, and test variant selection. Remove the standalone Takedown Editor and Takedown asset registration only after the Interaction Editor can author every legacy field.
5. Move game commands and graph values to the `ae.posedrive.interaction.*` namespace. Provide start/request, interrupt, state, recording and explain behavior through Interaction. Do not retain parallel public takedown commands or a standalone takedown graph node.
6. Migrate existing `.aetakedown` files and saved graph references losslessly. Keep a read-only legacy parser/converter until fixtures prove that all rows, role ids, contacts, links, correction windows, conditions, tolerances, approach settings, handoffs and ragdoll impulses survive conversion. Never silently discard or rewrite source assets on open.
7. Remove Takedown-only source files, tests, registrations and documentation after equivalent Interaction tests cover approach, synchronization, completion, interruption, missing characters, clip refusal, ragdoll fallback, recording/replay and old-file migration.

**Implementation order:** (a) add the versioned Interaction variant/execution data model and lossless legacy conversion with round-trip tests; (b) consolidate runtime/session/commands; (c) extend Interaction Editor and preview/test; (d) migrate asset/graph registration and remove duplicate Takedown surfaces. Each stage must leave existing projects loadable. No code is claimed migrated by this design entry.

### 21.30.1 Restore the master verification gate (2026-12-19)

**Design:** Resolve master failures independently before landing new locomotion
features. Linux CI explicitly selects all tests when the optional filter is empty
and rejects a successful process that ran no tests. Preserve the separate driver
checks. The repair does not modify the database format, the graph schema version,
or the plugin ABI.

A plugin may declare at most 64 visible and 64 hidden inspector fields. The two
budgets are independent so built-in compatibility settings cannot suppress
authorable controls. The saved setting bag supports both sets together, bounded
at 128 values; existing keys remain editable at capacity and duplicates do not
consume a descriptor slot. Reusable PoseDrive headers belong in the Runtime
module's exposed include directory. Conformed playback identifies pelvis and
feet from humanoid semantics, with the existing legacy labels usable as aliases.

Repair current-format inputs rather than registering retired import suffixes.
Validate .asset by its envelope kind, .astd for material sidecars and .ashd
as either a shader envelope or a recognizable, valid material graph. Fixtures
must exercise genuine production paths including sparse particle migration,
instance rendering submissions, and headless inspector behavior.

**Verification limits:** The initial unfiltered Linux run reproduced 76 failures.
Focused repairs are not a substitute for the rebuilt full suite and editor.
Audio fixtures use a null device. An instancing submission test does not prove
real driver image correctness. Native play, Windows, and Android are outside
this baseline gate.
