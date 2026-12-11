# PoseDrive

Animation search and movement intelligence for Afterlight Engine. Plan, audit and roadmap: `Documentation/Audit.md`.

```
PoseDrive/
  PoseDrive.plugin   Afterlight plugin descriptor; its presence makes this folder a plugin root (AEBT never gives its
                       files to the "Plugins" module that contains it)
  Config/              data files: posedrive.config.json (search cache, database limits, per-platform tiers)
  Rust/                the Rust search core (and StaticLib/, the plugin's own staticlib)
  Modules/
    Runtime/           PoseDriveRuntime (PluginCore): schema, database, builder, search, the Pose Search node's
                       decisions and the Pose Database document; built against the plugin SDK only
    Library/           PoseDriveLibrary (Plugin): the shared library. Its graph node (ae.graph), its editor (asset type,
                       windows, entity tab; ae.assets / ae.ui / ae.windows / ae.viewport) and the entry point
  Tests/               GoogleTest files, compiled into AETests through CoreTests.Build.cs
  Benchmarks/          the search benchmark gate: check_benchmark_gate.py, its baseline and its tests
  Documentation/
```

PoseDrive talks to the engine only through the plugin SDK (`Engine/PluginSDK`).

## What it does

- **Pose search**: a Pose Database (cooked from clips by a schema) is searched by a Rust core (scalar, AVX2 and NEON
  kernels; linear scan, KD-tree and VP-tree, chosen by measurement). The Pose Search graph node, the Pose Router and the
  traversal node use it. Numbers: `Documentation/Benchmarks.md`.

## Choose clips, assign tags, and build

1. Open a **Pose Database** asset and choose its animation library under **Clips**.
2. Check the animation’s **Select** column, then choose **Edit tags…**. A tap on the clip name can still select a single animation. If there are no tag names yet, the editor takes you to **Details → Tags** to define them.
3. To tag a group on touch, check individual animations or filter the list and use **Select all → Edit tags…**. Select all affects only visible animations and does not change build inclusion. Each tag shows its current count; **Keep** preserves differences, **Add to all** and **Remove from all** change only that tag. **Cancel** leaves the document unchanged.
4. **Apply** updates the document. **Save** writes the editable asset; **Save + Build** also rebuilds the searchable database. A run-only database does not require a "run" tag unless a search filter expects one.

**Pose Search** is for previewing and inspecting rather than assigning tags. **Clips** picks an animation, **Inspect** compares tags and similar poses, and **Movement** edits classification rules. On Android the clip list and preview have separate pages so movement controls do not cover the viewport. **Live Trace** is for a running graph, not the clip preview.

On Android, Pose Database also keeps **Preview** and **Analysis** on separate pages. Preview holds playback and overlays; Analysis holds channels, statistics, and similar-pose search. To compare a pose, pause it in Preview, choose **Analysis → Search → Find similar**, then return to Preview to see the ghosts.

## Inspect a live Pose Search decision

1. Start **Play** on a scene with an active Animation Graph whose output is driven by a Pose Search node.
2. Release the game mouse with **Esc** if needed. Open **Window > Pose Search...** in the Level Editor and choose a database (or use **Pose Search** beside Save in its Database editor), choose **Live Trace**, select the graph entity and node, and
   press **Start capture**. The stream ID distinguishes separate evaluator instances, even if an entity/node pair is reused.
3. Compare the requested and active Router rule/database, then inspect the playing, continuing, candidate and selected poses.
   Channel costs are the squared contributions from that decision's actual search; an em dash means unavailable, not zero.
4. Turn off **Follow latest** by stepping back with **Previous**, or use **Stop capture** to freeze the history. Only the
   newest 256 decisions are retained and the panel reports how many aged out. Leaving the panel stops recording, and
   stopping or pausing Play disconnects the source without discarding the inspectable history. Preview-only graphs cannot
   become live sources.

When testing a standalone game, build each used Pose Database before cooking. Cooking includes the .pddb search image beside
its typed .asset descriptor; stray .pddb files do not ship. The runtime discovers the pair without opening the editor.
The project’s plugin selection also ships in the cooked content. The destination still needs the matching PoseDrive binary
from the engine’s plugin bundle.
A cooked Android payload can be validated on a desktop host for content completeness, but that does not measure performance
or verify playback on an Android device.

## Canonical asset formats

- `.asset`: general engine assets; the envelope AssetKind distinguishes scenes, prefabs, meshes, textures, audio, VFX, data tables and PoseDrive data.
- `.arig`: rig and bone hierarchy.
- `.acast`: animation clips, animation libraries, motion montages and montage libraries, distinguished by AssetKind.
- `.astd`: standard materials.
- `.aorm`: packed occlusion/roughness/metallic texture data.
- `.ashd`: shaders and shader graphs.
- `.acpp`: C++-authored Blueprint graphs.
- `.plugin`: plugin manifest.
- **Movement, traversal and interaction**: typed `.asset` data files. Their internal asset kinds keep Pose Database,
  Pose Router, Traversal Rules, Environment Profile and Interaction data distinct without inventing per-feature extensions.

## Current interaction runtime note

The current directed-interaction implementation (still named Takedown in this branch pending the approved consolidation) needs no animation and no node on the characters: PoseDrive plays the row's clips on both of them over
`ae.character.v1`, places them, and hands them over (release or ragdoll, `ae.ragdoll.v1`) as the row says. The game
calls plugin commands (`ae.commands.v1`); a Blueprint or script calls them with the **Call Plugin Command** node
(`plugin.call` in script) and reads the answer with the Plugins nodes. The characters are named by their entity id
(**Get Entity Id** on an object).

| command (`ae.posedrive.takedown.` + ) | arguments | answer |
|---|---|---|
| `start` | `{"set","row"?,"attacker","victim","library"}` | `{"ok":true,"id","row"}` |
| `interrupt` | `{"id","reason"?}` | `{"ok":true}` |
| `state` | `{"id"}` or `{}` | state, finished, reason, ... or the number running |
| `recording` | `{"id"}` | the takedown's recording (JSON) |
| `explain` | `{"id"}` | the recording as lines to read |

Without `row`, the best row that fits where the two characters stand is played. Every answer is one JSON object with
`ok`; a refusal carries `error`.

## When a takedown goes wrong

Each takedown keeps a recording of every call it made to the world with the answer it got (the last 32 are kept).
`explain` tells it frame by frame (what was ordered, what the world refused). The recording is a bug report: load it
with `ParseTakedownRecording` and `ReplayTakedown` it against the set; the replay names the first call where today's code
differs from the recorded run, so a fix can be proved against the run that failed.

## Testing and gates

- `AETests` holds the plugin's tests (the Rust crate's own: `cargo test` in `Rust/`); `posedrive_fuzz_tests.cpp`
  mutates the cooked database, recordings and command arguments and expects a refusal, never a crash.
- `Benchmarks/check_benchmark_gate.py` compares a benchmark report with the recorded baseline (see `Documentation/Benchmarks.md`).

## Platforms

Linux x86-64 remains the continuously tested desktop target. The Windows library is declared, but its plugin binary still depends on the Windows CI link result. The Rust core has scalar, AVX2 and NEON kernels; NEON is selected only on AArch64 and the scalar path remains available as a fallback.

Android is an opt-in plugin target on the same Android ABI matrix as Afterlight: `arm64-v8a` and `x86_64`. AEBT builds the plugin's Rust static library for the selected Android Rust target and links the plugin shared object into `Plugins/PoseDrive/libPoseDriveLibrary.so`; the Android package step validates the ELF machine against the package ABI. The CI Android release job is the build/package gate for both ABIs. This does not claim physical-device validation: the plugin must still be exercised on real Android hardware before declaring device-level verification complete.

PoseDrive is disabled by default. A project must explicitly enable it in the Plugins window; it is not loaded merely because its library is present.

Pose Search opens a separate desktop window. On Android it uses an editor page on the existing app surface, not a second Activity. **File > Close Pose Search** returns to the previous view and prompts before discarding unsaved changes. Opening a database asset itself still opens the Database editor.
