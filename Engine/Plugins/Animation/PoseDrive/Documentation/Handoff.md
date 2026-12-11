# PoseDrive handoff: everything that is left

PoseDrive is the Westward Studio animation pose-search plugin (C++ and Rust) at `Engine/Plugins/Animation/PoseDrive`. PR 347 (phases 6 to 10, editors, graph slots) is merged. Read `Audit.md` first, sections 19 to 21.23: it records what is done and every honest limit. Do not redo finished work.

## How to work

- Production grade. No placeholders, no sloppy UX, every control must work. Add tests wherever the code is not pure drawing.
- Never name other game engines in repository content.
- Flat folders. Each name is exactly one `.h` and one `.cpp`.
- No hardcoded animation names or mappings: everything comes from data.
- Commit as "Westward Studio" with no attribution or co-author lines. Short, plain messages.
- Update `Audit.md` for every step: what was added and its honest limits. State a design in `Audit.md` before building anything marked "design first".
- Start from the latest master on a new branch. Open a pull request only if the owner asks.
- A new push cancels the running CI of the previous commit. Wait for CI to finish before pushing again. A red "All CI Checks" after a cancelled run is not a real failure: check the jobs.
- GitHub only through `gh api` (REST).

## Verify before every commit

Run from the repository root. Builds take minutes: run them in the background and poll.

```bash
./aebt build AETests Linux Debug && .aebt/bin/Linux/Debug/AETests
./aebt build AEditor Linux Debug
python3 Engine/Tools/test_aebt.py
bash Engine/Tools/check_panel_includes.sh
python3 Engine/Tools/check_math_boundary.py
python3 Engine/Tools/check_engine_vocabulary.py
python3 Engine/Tools/check_editor_ui_colors.py
```

The full `AETests` run must be a fresh log with every test passing (6415 at the time of writing). Every `std::` facility used in an editor panel file needs its own header.

## A. Seven Codex review findings (fix first)

Check each against the code, fix the root cause, add a test where it makes sense.

1. `Engine/PluginSDK/Internal/plugin_manager.cpp` near line 323: if discovery records an invalid manifest with an ID before a valid plugin with the same ID, the dependency lookup returns the failed record and a dependent plugin fails although the valid provider can load. Select the accepted record or reject duplicate IDs consistently.
2. `Engine/Tools/AEBT/aebt.py` near line 1215: plugin modules are skipped when building game targets (`AERuntime`), yet manifests are still packaged, and `Engine/App/Internal/main.cpp` sets no `enginePluginsDirectory`. A clean game build cannot register PoseDrive's graph nodes or commands. Build and package plugins for game targets and make them discoverable.
3. `Modules/Runtime/Internal/posedrive_async_build.cpp` near line 38: `BuildOptions::scaling` is a raw pointer moved into a detached job. If the caller releases the `SharedScaling`, the worker reads freed memory. Copy the scaling into the job and rebind, or enforce the lifetime.
4. `Modules/Runtime/Internal/posedrive_interaction_commands.cpp` near line 105: a start request for a character in a running takedown, naming a different animation library, calls `m_prepare` before `TakedownSessions::Start` rejects it. `Prepare` replaces the clip binding the active driver uses, so a failed request disturbs the running takedown. Check eligibility first or restore the bindings on failure.
5. `Modules/Library/Internal/posedrive_character_world.cpp` near line 29: after 256 distinct characters the cache evicts the smallest ID without checking whether its takedown is running, and the map is not cleaned when sessions finish. An evicted active character cannot resolve its clip. Evict only inactive bindings.
6. `Engine/PluginSDK/Expose/ae_plugin.hpp` near line 1381: a callback that unregisters leaves its slot, and its captured state, in the static `UpdateSlots` vector until unload. Registration churn grows memory. Reclaim retired slots once no callback is running.
7. `Engine/Tools/AEBT/aebt.py` near line 898: two plugins in different categories with the same folder name flatten to the same `Plugins/<name>` destination, so the later copy overwrites the earlier manifest. Keep a unique destination or reject the collision.

## B to G: work that needs no owner decision

- **B. Environment Analysis editor.** Author and test the environment profile (probes, shapes, layer mask) in the editor, with a test strip like the Router and Movement editors. The probe and shape numbers are hand-written today (Audit 21.16).
- **C. Trajectory facing arrows.** The Trajectory checkbox in the Pose Database editor preview (`TrajectoryViewBones` in `posedrive_database_editor.cpp`) draws only `TrajectoryPosition`. Draw `TrajectoryFacing` channels as arrows.
- **D. Unify Takedown under Interaction.** Follow the design in Audit 21.30. Convert the legacy row model and `.aetakedown` assets losslessly into versioned Interaction variants; consolidate runtime/session/commands; extend the Interaction Editor; then remove standalone Takedown editor, asset, graph and command surfaces only after migration tests pass.
- **E. Palette settings.** Describe the settings of `posedrive.pose_search` and `posedrive.traversal_search` (about fifty each) so they appear in the graph palette. The `SearchField` lists are in `Modules/Runtime/Internal/posedrive_pose_search_fields.cpp` (Audit 21.19).
- **F. Screenshots.** Take screenshots of the new editor controls in a running editor: Copies column, Mirror on/off, Speeds, Mirror section, Needs column and dialog, Trajectory checkbox. Record what you saw, and any defect, in `Audit.md`. None of these has been seen in a running editor yet.
- **G. Performance gate as a CI job.** The gate is a script today (`Benchmarks.md`). Add it to the CI workflow only if you can run the workflow; otherwise leave it and say why.

## H to J: work the owner now wants included

These need an engine or API decision, which the owner has now handed over. For each, write the proposed design in `Audit.md` first, keep it small and reversible, version any new SDK service like the existing ones, and test it. Two items that looked open earlier are already done: the ragdoll service (`ae.ragdoll.v1`, Audit 21.8) and the script and blueprint bridge for plugin commands (`plugin.call`, "Call Plugin Command" node, Audit 21.6 and 21.7). Do not redo them.

- **H. Mirror flag in the engine animation graph playback.** Mirrored copies exist in the database (Audit 21.20) but the graph cannot play a clip mirrored, so the Pose Search node never picks one. Add a mirror flag to the host clip request (`AnimationHostClip` and the evaluator that applies it) so the node can select and play a mirrored copy, with the joint pairs coming from the database.
- **I. Interaction runtime driver and commands.** The takedown has a driver, sessions and commands (`posedrive_takedown_driver`, `posedrive_takedown_sessions`, `posedrive_takedown_commands`, Audit 21.5). Check whether interaction has the same; if not, build the equivalent over `InteractionHub` and `PairSync` so a game can start, state and interrupt an interaction through plugin commands, with entity ids as the takedown commands do.
- **J. Graph numbers written from a running session.** The takedown and interaction nodes read `takedown.active/.time/.rate/.row/.side` and `interaction.role` but do not move characters (Audit 21.2, 21.3). Make the runtime write those numbers into both characters' graphs from a running session, so a graph that holds the node follows the takedown without game code. Also settle the known limit that a movement system (character controller) can overwrite `setPose` on the next step (Audit 21.5, limit 3): for example by asking the host to pause the movement system of a character while it is in a session.

## Done so far (do not redo)

- Pose Database: schema, builder, index, search, Rust core, async and incremental build, shared scaling, mirror and time-warp copies (Audit 19, 21.20).
- Editors: Pose Database (Channels, Statistics, Search, Movement tabs, Trajectory view 21.21, Needs column 21.22), Router, Interaction, Traversal, Environment profile editor basics. The standalone Takedown Editor remains legacy-only and is scheduled for consolidation under Interaction (Audit 21.30).
- Paired interaction foundations: InteractionHub/PairSync and the legacy directed-pair driver, sessions, commands, ragdoll handoff, recording/replay/explain and fuzzing (Audit 20–21). The legacy directed-pair implementation is not yet consolidated; see Audit 21.30.
- Runtime: movement categories and environment probes, traversal library and search, interaction sets and flow, takedown sets, flow and runtime driver, record and replay, fuzzing, performance baseline (Audit 20, 21).
- Graph nodes: single-slot nodes for takedown and interaction, slots for pose search and traversal search (21.17 to 21.19).
- Build: Windows plugin link without `-ldl` (21.23).
