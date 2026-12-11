# MotionRig 0.1

Experimental C++ animation plugin. The first milestone supplies **Hand Anchor** and
**Two Bone Arm IK** as single-input nodes in the existing Animation Graph editor.

## Use

1. Build the editor normally with AEBT. MotionRig's library and descriptor are shipped
   with the other plugins. Enable MotionRig for the project; it is disabled by default.
2. Open an animation graph with a preview skeleton. Add **Hand Anchor**
   (registered name `motionrig.hand_anchor`) or **Two Bone Arm Ik** (`motionrig.two_bone_arm_ik`).
3. Connect an animated pose to the node's input, then its output to the graph output.
4. Choose the upper arm, its direct child forearm, and the forearm's direct child hand
   in the bone pickers. Twist bones between these joints are not supported in this milestone.
5. For Hand Anchor, choose a head/chest/weapon bone outside the solved arm chain.
   Set Target X/Y/Z to the desired offset in the anchor's local coordinates, in meters.
   For Two Bone Arm IK, Target X/Y/Z is a point in skeleton coordinates.
6. Set the elbow direction, blend weight and elbow bend limits. Enable **Elbow follows anchor**
   to rotate that direction with the anchor on Hand Anchor nodes.
   Zero degrees is straight. Rotation X/Y/Z/W is a quaternion, normalized by the solver;
   Hand Anchor interprets it relative to the anchor, and Arm IK in skeleton coordinates.
   Disable Orient Hand to retain the hand's local animated rotation.
7. Optional target and weight parameter names read a Vector3 and a float from the graph.
   Missing or invalid named parameters preserve the input and produce a diagnostic.

At full weight a reachable target preserves the hand's offset and orientation as the
anchor moves. Unreachable targets clamp to arm length and elbow limits, so the requested
hand-to-anchor distance cannot be maintained outside that reach. Partial weights blend
local rotations with the input animation. Active ragdoll weight fades the modifier out.

The graph editor shows solver diagnostics. Missing plugins and failed instance creation
pass a modifier's input through. Bone selections use exact, case-sensitive names.

## Runtime contract

- `Runtime/Expose`: public settings and solver entry point.
- `Runtime/Internal`: analytic two-bone solve and transform calculations.
- `Library/Internal`: plugin registration, graph parameters and editor field descriptions.
- SDK `ae.graph.v1` minor 3 appends a size-checked pose-modifier callback after the existing
  palette flags. Older playback descriptors remain supported. Rebuild early experimental
  MotionRig binaries for this layout; new binaries check host support before registering.
- At most 256 parent-first bones. The arm must contain three distinct contiguous joints.
- No heap allocation during `ApplyArm` or its normal plugin evaluation path. Scratch
  space is bounded stack storage. Instances do not share mutable solver state.
- Rotation-only commit: translation and scale remain owned by the input animation.
  All returned rotations are validated before any result is committed.
- Positive uniform scale is supported. Nonuniform/negative scale, malformed hierarchies,
  degenerate limbs and nonfinite values preserve the input with diagnostics.
- Different instances can evaluate concurrently. Unload waits for in-flight plugin calls.

## Validation and remaining work

Solver tests cover anchor pitch sweeps, orientation, reach and bend limits, unequal limbs,
zero weight, blending, bad inputs, uniform scale and concurrent independent characters.
Host tests cover transactional pose commit, old ABI descriptors, unload and bone fields.
These are included in the `AETests` target. The headless Linux harness also runs the real
plugin through the graph evaluator, covering live setting edits without resetting the input
clip, repairing bone selections during playback, plugin reload, cloned graphs, delayed plugin
resources, and parameter/ragdoll weights. A parented torso/shoulder/neck/head clip
checks hand offset and elbow continuity over 120 preview frames.
ASan/UBSan are enabled by default. From the repository root, with ThirdParty dependencies populated:

```sh
cmake -S Engine/Plugins/Animation/MotionRig/Tests -B .aebt/motionrig-headless -DCMAKE_BUILD_TYPE=Debug
cmake --build .aebt/motionrig-headless -j4
ctest --test-dir .aebt/motionrig-headless --output-on-failure
```

The solver benchmark is built separately in `Benchmarks/`; it is not part of `AETests`.
For solver CPU measurements on the target machine, build without sanitizers:

```sh
cmake -S Engine/Plugins/Animation/MotionRig/Tests -B .aebt/motionrig-perf -DCMAKE_BUILD_TYPE=Release -DMOTIONRIG_SANITIZERS=OFF
cmake --build .aebt/motionrig-perf --target MotionRigBenchmark -j4
.aebt/motionrig-perf/MotionRigBenchmark
```

The benchmark prints per-call and per-frame CPU time for 1 or 100 characters. It excludes
animation graph evaluation, skinning, rendering, and device-specific work. Its values are
measurements, not a frame-rate guarantee. No window or graphics context is created by this harness. It does not replace testing the editor UI.
Authored settings changes recreate only the affected external node. Registry changes let an
existing graph recover after plugin reload without resetting its input clip or state machine.

This is not a production or AAA certification. Full editor linking/playback and Android /
Windows device measurements are still required. Dedicated target/pole viewport gizmos,
external camera transform bindings, twist-bone distribution, shoulder/wrist constraints,
recoil, aim chains, foot IK and automatic skeleton mapping are subsequent milestones.
