# MotionRig 0.1

Experimental C++ animation plugin for the Animation Graph editor. It supplies
**Hand Anchor**, **Two Bone Arm IK**, **Planted Turn** and **Eye Focus** as single-input
pose modifiers.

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

## Editor hand target

In the Entity Editor, open the Animation Graph dock, turn on **Preview**, and select a
MotionRig **Hand Anchor** or **Two Bone Arm IK** node. The viewport draws a labeled
translation gizmo at its fixed hand target. Drag a colored axis or plane to change the
target; the whole gesture is a single graph undo step. Press **Esc** while dragging to
cancel. The target is stored in anchor space for Hand Anchor, and in skeleton space
for Two Bone Arm IK. A target driven by a graph parameter has no editable handle.
The handle marks the requested target, which can be beyond the solved hand's reach.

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
Windows device measurements are still required. A dedicated elbow pole gizmo,
external camera transform bindings, twist-bone distribution, shoulder/wrist constraints,
recoil, aim chains, foot IK and automatic skeleton mapping are subsequent milestones.

### Viewport reach guide

With a fixed Hand Anchor or Two Bone Arm IK node selected in the Entity Editor preview, the
solid reach line shows the posed shoulder-to-hand reach used by the arm solve, and a dashed
head ruler shows the straight-line head-to-hand distance in world meters. The neutral
head-to-shoulder line closes the triangle. Set **Head ruler bone** if the skeleton uses a
different joint name; this does not change the solve anchor. If no head joint resolves, only
the reach line is shown. A dashed warning-colour gap shows when the posed hand differs from the
requested target, for example at the elbow limits or at partial weight. The target remains
draggable; the existing shoulder-based IK clamp limits the pose without stretching or
rewriting the authored target. The head ruler never drives the pose.

#### Head Aim

Enable **Head Aim** on a Hand Anchor and select the head joint as its **Anchor bone**. Match
**Head forward X/Y/Z** to the head bone's local forward axis (default +Z), then set **Aim distance**
or drag the viewport target. In this mode the drag only changes distance along the head ray.
The IK picks the nearest reachable distance on that forward ray, respecting shoulder reach and
elbow limits. If the ray misses the reach region completely, the modifier preserves the input
pose rather than pulling the hand off the ray. Full weight keeps the solved hand on the ray;
partial weight still blends with the original pose. Head Aim cannot use a Target parameter.
The dashed head guide shows the head ray, the label measures the actual head-to-hand distance, and
the warning-colour segment shows any difference between the posed hand and the requested target.

### Look At spine assist

For broad turns, select the head as the first **Bone** on the editor's built-in
Look At node, then use the **Spine** picker to add the actual spine ancestors.
A Look At with no extra bones keeps its old behavior. The upper spine starts
to join after about 45 degrees of yaw; the lower spine joins later, with a
smaller share. Spine Assist caps the torso contribution at 45 degrees total
(and less with fewer spine bones). The head resolves the rest using its own
clamp up to 75 degrees, and its alpha.
Spine yaw uses the torso-to-head axis, so a small pitch-only look does not
turn the torso. Use spine bones above the hips. The skeleton root and standard
hip/pelvis names are skipped. Larger turns should use a body-turn or step
animation upstream, not more twist in the Look At node. Put the shared target
outside the driven hierarchy. Evaluate any Hand Anchor Head Aim after this
Look At so it sees the new head pose.

When a target crosses directly behind the assisted rig, the Look At keeps
the current side inside the rear band (within 12 degrees of straight back).
Once the target moves clearly to the opposite side, the head and spine
follow one bounded turn through the front. There is no automatic turn or
step of the feet; a larger body turn still belongs to the input animation.
This steering state is runtime-only, and does not change plain Look At.

### Body-relative elbow clearance

Set **Elbow frame** to a torso bone to author the elbow direction in that
bone's local axes. It takes precedence over **Elbow follows anchor**. The
direction is a preferred bend, not a locked elbow position.

Enable **Elbow body clearance**, select the face and chest proxy bones and
tune the bone-local centers and radii to the character. A zero proxy radius
disables that sphere. **Forearm radius** adds a thickness margin around
the elbow-to-wrist segment. The solver adjusts around the wrist ray
without changing the resolved wrist position, elbow bend limits or bone
lengths. As space opens, it eases back toward the guide along a clear arc.

This is an opt-in two-sphere clearance check, not mesh collision. Full
weight is required to guarantee the output matches the checked pose.
If the wrist target or elbow limits leave no clear bend, MotionRig keeps
the resolved wrist and reports the clearance limit instead of stretching
the arm. Use different proxy settings for different character proportions.


### Planted Turn

Add **Planted Turn** after **Look At** and before **Hand Anchor** for a
stationary character. Share one Look At target bone between Planted Turn and
Look At; it must not move with the pelvis. Set **Preserve look bone** to the
head to keep the incoming gaze orientation. Pick the pelvis and two direct
thigh → shin → ankle chains. Use the skeleton's vertical axis and the
pelvis-local forward axis. With these axes set, the pelvis contributes to
large turns and eases back toward neutral when the target crosses behind.

The input pose supplies the two ankle frames. With **Step to Turn** off, the
node preserves both input ankle positions and orientations, changing only
rotations; a pose with legs at their reach limit receives less pelvis turn.

For a stationary stance already on level ground, **Step to Turn** optionally
rotates the stance one foot at a time. The supporting ankle keeps its last
landed position and orientation. The other foot follows a bounded lift arc,
then replants before the next step. **Step threshold**, **Step lift** and
**Step duration** set when and how it moves. If the source pose starts moving
its feet or pelvis, the node releases its cached stance rather than dragging
the animated feet back. Use this in an idle/standing branch, not during
locomotion or on uneven terrain. The node does not know where the ground is
and does not adjust entity translation.

### Quick Setup

Select a MotionRig node in the Entity Editor graph. In the right inspector,
**Map Left** or **Map Right** binds a Hand Anchor or Arm IK node; **Map Stance**
binds both legs, pelvis and orientation axes on Planted Turn. This explicit
action replaces the matched fields on that node, and one **Undo** restores
them. It never renames bones, changes the skeleton asset, creates a target or
overwrites target settings. Review the result on the preview. Direct leg and
arm chains are required; uncertain axes or ambiguous chains are reported
instead of silently forcing them.

### Calibrating body clearance

Set the two spheres in the chosen bones' local frames; the defaults are not
a fit for every character. Review the arm as the head and chest rotate. If a
sphere reports a blocked bend, inspect the corresponding area of the posed
skin before shrinking a radius or moving the hand.

For an example of the scale involved, a fit to the CesiumMan sample's
dominant head and chest skin regions used these meters/axes in its original
bone frames. These are per-rig settings, not global defaults:

| Control | Bone | Center XYZ (m) | Radius (m) |
| --- | --- | --- | ---: |
| Face | `Skeleton_neck_joint_2` | `(0.14785, -0.00499, -0.01407)` | 0.19847 |
| Chest | `torso_joint_3` | `(-0.00870, -0.00499, -0.01531)` | 0.12305 |

The test used a 0.030 m forearm radius and chest-local elbow direction
`(-0.51095, 0.68258, -0.52250)`. In one 14-second editor sweep, the
25 cm head-to-wrist target was retained and the forearm capsule cleared
the sampled posed head and chest triangle regions. This does not imply
whole-mesh collision detection or guarantee the same fit for other poses.

### Eye Focus

Add **Eye Focus** (`motionrig.eye_focus`) downstream of the final body/head pose, for
example `Clip → Look At → Planted Turn → Eye Focus → Output`. It does not rotate the
head or replace the existing Look At. Select the same detached **Look target** as
Look At, a head, and two independently skinned eye bones below the head. Set the
head-local forward/up and each eye's local optical axis to match the rig. The defaults
are +Z forward and +Y up, not an assumption about imported rigs.

The center gaze has separate yaw and pitch limits. The two eyes then aim at a virtual
point on the shared ray, with convergence capped per eye (6° by default; zero keeps
the gaze parallel). This avoids exaggerated near-target convergence. As the target
approaches the edge of the forward hemisphere, gaze blends back toward the incoming
animation rather than flipping through the head. **Response** controls exponential
easing while the graph advances; zero snaps on positive time. Paused updates retain
the previous gaze state. Missing or ambiguous eye bindings leave the input untouched.
Only eye-local rotations are written; this feature does not solve eyelids, blinks,
expression-driven eyes, or eye/eyelid mesh collisions.

Fit the gaze limits to the actual skin, not just to the visible bone rotations.
For example, the [pixiv/VRM consortium bone-gaze sample](https://github.com/vrm-c/vrm-specification/tree/master/samples/VRM1_Constraint_Twist_Sample)
authors narrow eye ranges. In the fixture's imported joint frames, head forward is
+Y, head up is +X, and both optical axes are +Z. Set a small shared yaw/pitch
(e.g. 9° here) and verify side, near and rear-target sweeps in the viewport. The
skinned iris may clip behind its eyelids long before a mathematical bound is reached.
