/* Copyright (c) 2026 Westward Studio. All Rights Reserved. */

#ifndef AE_PROJECT_H
#define AE_PROJECT_H

/*
 * ae.project.v1 -- what a plugin can read of the open project. It is a runtime service: the editor and a shipped game
 * both offer it, so a plugin finds its assets the same way in either.
 *
 *   - the project's content root and the files registered under it, with the GUID of each;
 *   - the file an asset GUID names;
 *   - the payload of an engine asset file (the `.ae*` envelope).
 *
 * Nothing here writes: a plugin writes the files of its own asset types through ae.assets.v1.
 */

#include "ae_plugin_abi.h"

#ifdef __cplusplus
extern "C" {
#endif

#define AE_SERVICE_PROJECT "ae.project.v1"
#define AE_CAPABILITY_PROJECT_READ "ae.project.read"

/* Called once per file. `relativePath` is from the project's content root. */
typedef void (*AeProjectFileFn)(void* user, const char* relativePath, uint64_t guid);

typedef struct AeProjectService {
    AeServiceHeader header;

    /* The project's content root. Copies it to `buffer` (NUL-terminated, cut to `capacity`) and returns the size it
     * needs, NUL included; 0 when no project is open. */
    uint32_t (*copyContentRoot)(const AeHost* host, char* buffer, uint32_t capacity);

    /* Calls `callback` for every registered file of the project with this extension (NULL: every file). Returns how
     * many it called it for. */
    uint32_t (*listFiles)(const AeHost* host, const char* extension, AeProjectFileFn callback, void* user);

    /* The file of an asset, by its GUID: copied like `copyContentRoot`; 0 when the GUID is unknown. */
    uint32_t (*resolveGuid)(const AeHost* host, uint64_t guid, char* buffer, uint32_t capacity);

    /* The payload of an engine asset file (a `.ae*` envelope), copied to `data`. Returns the payload's size; 0 when the
     * file is missing, is not an envelope of `kind` (AE_ASSET_KIND_*), or is empty. Only what fits in `capacity` is
     * copied: call again with a bigger buffer when the size is larger. */
    uint32_t (*readAssetFile)(const AeHost* host, const char* absolutePath, uint32_t kind, uint8_t* data, uint32_t capacity);

    /* Minor version 2: calls `callback` for registered project assets whose envelope header has `kind`.
     * Reads only the fixed-size asset header, never the payload. */
    uint32_t (*listAssets)(const AeHost* host, uint32_t kind, AeProjectFileFn callback, void* user);
} AeProjectService;

/* Stable kind numbers used by typed asset registration and project read/write services. */
#define AE_ASSET_KIND_SCENE 1u
#define AE_ASSET_KIND_PREFAB 2u
#define AE_ASSET_KIND_MESH 5u
#define AE_ASSET_KIND_TEXTURE 6u
#define AE_ASSET_KIND_SHADER 7u
#define AE_ASSET_KIND_MATERIAL 8u
#define AE_ASSET_KIND_DATA_TABLE 10u
#define AE_ASSET_KIND_AUDIO 11u
#define AE_ASSET_KIND_ANIMATION 12u
#define AE_ASSET_KIND_SKELETON 13u
#define AE_ASSET_KIND_ANIMATION_LIBRARY 14u
#define AE_ASSET_KIND_FONT 15u
#define AE_ASSET_KIND_MOTION_MONTAGE 16u
#define AE_ASSET_KIND_MONTAGE_LIBRARY 17u
#define AE_ASSET_KIND_BLUEPRINT 18u
#define AE_ASSET_KIND_PARTICLE_SYSTEM 19u
#define AE_ASSET_KIND_POSE_DATABASE 20u
#define AE_ASSET_KIND_POSE_ROUTER 21u
#define AE_ASSET_KIND_POSE_TRAVERSAL 22u
#define AE_ASSET_KIND_POSE_ENVIRONMENT 23u
#define AE_ASSET_KIND_POSE_INTERACTION 24u
#define AE_ASSET_KIND_POSE_TAKEDOWN 25u
#define AE_ASSET_KIND_POSE_SCHEMA 26u

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* AE_PROJECT_H */
