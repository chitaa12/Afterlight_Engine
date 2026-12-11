/* Copyright (c) 2026 Westward Studio. All Rights Reserved. */

#ifndef AE_ANIMATION_H
#define AE_ANIMATION_H

/*
 * ae.animation.v1 - animation clips, read only.
 *
 * Capability: "ae.runtime.animation".
 *
 * A plugin that works from animation (a pose search, a retargeter, an analysis tool) loads a clip by path and reads its
 * skeleton and the transforms of its bones at any time. It does its own maths on them: the clip's rotations are
 * quaternions (x, y, z, w), its positions metres, and every transform is local to the bone's parent.
 *
 * A clip handle is valid until it is released or the plugin unloads (the host releases what is left).
 */

#include "ae_plugin_abi.h"

#ifdef __cplusplus
extern "C" {
#endif

#define AE_SERVICE_ANIMATION "ae.animation.v1"
#define AE_CAPABILITY_RUNTIME_ANIMATION "ae.runtime.animation"

typedef uint64_t AeClip; /* 0 is no clip */

typedef struct AeClipInfo {
    uint32_t structSize;
    double durationSeconds;
    uint32_t boneCount; /* the rest skeleton's bones; 0 for a clip with no skeleton */
    int32_t skeletal;   /* the clip animates a skeleton */
    int32_t conformed;  /* retargeted to the humanoid: its bones carry the humanoid's names and frames */
} AeClipInfo;

typedef struct AeRestBone {
    uint32_t structSize;
    const char* name; /* valid until the clip is released */
    int32_t parent;   /* index in the same list (parents come first), -1 for a root */
    float position[3];
    float rotation[4]; /* x, y, z, w */
    float scale[3];
} AeRestBone;

typedef struct AeBoneTransform {
    float position[3];
    float rotation[4]; /* x, y, z, w */
    float scale[3];
} AeBoneTransform;

typedef struct AeClipEvent {
    uint32_t structSize;
    double timeSeconds;
    const char* id; /* valid until the clip is released */
} AeClipEvent;

typedef struct AeClipFileSummary {
    uint32_t structSize;
    double durationSeconds;
    int32_t conformed;
    int32_t hasRest;
    int32_t hasBoneTracks;
    uint32_t objectSampleCount;
    uint32_t eventCount;
    uint32_t boneTrackCount;
    uint32_t objectTrackCount;
    uint32_t restBoneCount;
    uint32_t morphTrackCount;
} AeClipFileSummary;

typedef struct AeAnimationService {
    AeServiceHeader header;

    /* Loads a clip file (UTF-8 path). 0 when it cannot be read or is not a valid clip. */
    AeClip (*loadClip)(const AeHost* host, const char* path);
    void (*releaseClip)(const AeHost* host, AeClip clip);
    AeResult (*clipInfo)(const AeHost* host, AeClip clip, AeClipInfo* info);
    /* The clip's own id (NUL-terminated copy-out: the size needed, NUL included; 0 for an unknown clip). */
    uint32_t (*clipId)(const AeHost* host, AeClip clip, char* buffer, uint32_t capacity);
    AeResult (*restBone)(const AeHost* host, AeClip clip, uint32_t index, AeRestBone* bone);
    /* The local transform of every rest bone at `timeSeconds`: clamped to the clip, or wrapped when `looping`. A bone
     * the clip does not animate keeps its rest transform. `count` must be the clip's boneCount. */
    AeResult (*sampleLocal)(const AeHost* host, AeClip clip, double timeSeconds, int32_t looping, AeBoneTransform* out,
                            uint32_t count);
    /* Version 2. The clip's events (an id at a time), in time order. A plugin checks `header.version >= 2` (and that
     * `header.structSize` covers these members) before calling them. */
    uint32_t (*eventCount)(const AeHost* host, AeClip clip);
    AeResult (*clipEvent)(const AeHost* host, AeClip clip, uint32_t index, AeClipEvent* event);
    /* Version 3. Inspects a UTF-8 clip file or model.asset#Take without making a handle or loading tracks.
     * On failure the summary is untouched. Metadata inspection does not replace full clip validation. */
    AeResult (*inspectClipFile)(const AeHost* host, const char* path, AeClipFileSummary* summary);
} AeAnimationService;

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* AE_ANIMATION_H */
