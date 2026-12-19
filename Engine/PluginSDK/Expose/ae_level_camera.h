// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#pragma once
#include "ae_plugin_abi.h"

#define AE_SERVICE_LEVEL_CAMERA "ae.levelcamera.v1"
#define AE_CAPABILITY_EDITOR_LEVEL_CAMERA "ae.editor.levelcamera"
#define AE_LEVEL_CAMERA_INTERFACE 1u

/* Orbit angles and vertical FOV in radians. Facing: free, top, bottom, front, back, right, left. */
typedef struct AeLevelPose {
    uint32_t structSize;
    float x, y, z, yaw, pitch, distance, fovY;
    uint32_t orthographic, facing, automaticOrtho;
} AeLevelPose;

/* Canonical UTF-8 paths, never truncated. Project file or standalone editor working directory. */
typedef struct AeLevelCamera {
    uint32_t structSize;
    AeLevelPose pose;
    char project[4096], level[4096], userData[4096];
} AeLevelCamera;

typedef struct AeLevelCameraService {
    AeServiceHeader header;
    /* UI thread, saved Level in Edit mode only. Initialize out->structSize before capture.
       Restore the edited pose only if the same project and Level are still active. */
    AeResult (*capture)(const AeHost*, AeLevelCamera* out);
    AeResult (*restore)(const AeHost*, const AeLevelCamera* view);
} AeLevelCameraService;

#ifdef __cplusplus
inline bool AeValidLevelPose(const AeLevelPose& p) noexcept {
    const auto within = [](float value, float limit) noexcept { return value >= -limit && value <= limit; };
    return p.structSize >= sizeof(p) && within(p.x, 1e8F) && within(p.y, 1e8F) && within(p.z, 1e8F) &&
           within(p.yaw, 1e6F) && within(p.pitch, 3.142F) && p.distance >= 0.02F && p.distance <= 50000.F &&
           p.fovY >= 0.349F && p.fovY <= 2.095F && p.orthographic <= 1 && p.facing <= 6 &&
           (p.automaticOrtho == 0 || (p.automaticOrtho == 1 && p.orthographic && p.facing));
}
#endif
