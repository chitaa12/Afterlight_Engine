# Afterlight Asset and Humanoid Naming Conventions

Copyright (c) 2026 Westward Studio. All Rights Reserved.

## Native asset extensions

New Afterlight-authored assets use these short extensions:

| Asset | Extension |
|---|---|
| Scene | `.ascn` |
| Saved Entity / prefab | `.aentity` |
| Widget Blueprint | `.awbp` |
| Model | `.amdl` |
| Texture | `.atex` |
| Material | `.amat` |
| Shader | `.ashd` |
| Animation | `.aanm` |
| Skeleton | `.askl` |
| Animation Library | `.aanl` |
| Montage | `.amnt` |
| Blueprint | `.abp` |
| VFX | `.avfx` |
| Audio | `.aaud` |
| Font | `.afnt` |
| Data Table | `.atbl` |
| Pose Database | `.apdb` |
| Pose Router | `.aprtr` |
| Traversal | `.atrv` |
| Environment | `.aenv` |
| Interaction | `.aint` |
| Takedown | `.atkd` |

The existing `.aemontagelib`, `.aebundle`, and `.aesave` formats remain unchanged because no replacement was agreed for them.

### Compatibility

The runtime registry accepts both the short extensions above and the previous long extensions. Both resolve to the same existing `AssetKind` and universal AE envelope; this change does not alter the binary envelope version or payload schema. Existing project files are not renamed automatically. Older entity prefab paths (`.aent`, `.apfb`, `.aeprefab`, and Prefab-typed `.asset`) stay readable. `CanonicalAssetExtensionForExtension()` provides the short extension for known legacy/canonical pairs.

## Humanoid bone names

Afterlight-authored humanoid skeletons use:

| Prefix | Role |
|---|---|
| `AE` | Normal deform / humanoid bone |
| `AES` | Socket / attachment bone |
| `AEI` | IK bone |
| `AEH` | Helper bone |

The final side token is:

| Token | Meaning |
|---|---|
| `CE` | Center / unpaired |
| `LE` | Left |
| `RE` | Right |

Examples: `AE_Hips_CE`, `AE_Spine_CE`, `AE_UpperArm_LE`, `AE_UpperArm_RE`, `AES_Hand_LE`, `AEI_Foot_RE`, `AEH_Knee_LE`.

Use `MakeAfterlightBoneName()` to format a canonical retarget bone key. The existing `MakeBoneKey()` and `MakeHumanoidBoneName()` contracts remain intact for reference-skeleton and imported-rig compatibility. Imported Mixamo, Unreal, and Call of Duty bone names are source data: map them through the retarget matcher rather than renaming source joints in place.
