/* Copyright (c) 2026 Westward Studio. All Rights Reserved. */

#ifndef AE_ASSETS_H
#define AE_ASSETS_H

/*
 * ae.assets.v1 - asset types of a plugin.
 *
 * Capability: "ae.editor.assets". Editor only. UI thread only.
 *
 * A plugin registers an asset type of its own (a file extension, a name, a place in the + Add menu); the editor then
 * lists those files in the Asset Table with the type's name, offers "Create" in the Add menu, and calls the plugin when
 * the user opens one, and the plugin writes the files of its own types. Reading the project's files is ae.project.v1.
 *
 * Paths are UTF-8, absolute unless a function says otherwise.
 */

#include "ae_plugin_abi.h"
#include "ae_project.h"

#ifdef __cplusplus
extern "C" {
#endif

#define AE_SERVICE_ASSETS "ae.assets.v1"
#define AE_CAPABILITY_EDITOR_ASSETS "ae.editor.assets"

#define AE_ASSET_TYPE_HIDE_FROM_ADD 1u

typedef struct AeAssetTypeDesc {
    uint32_t structSize;
    /* With the dot, lower case: ".asset" for typed engine assets. */
    const char* extension;
    /* What the Add menu and the Asset Table show: "Pose Database". */
    const char* label;
    /* The + Add submenu the entry goes under ("Animation"); NULL puts it at the top level. */
    const char* addGroup;
    /* Writes a new, valid asset at `absolutePath`. Return AE_OK on success. */
    AeResult (*create)(void* user, const char* absolutePath);
    /* The user opened `absolutePath` (double click, Open). Return AE_OK when the plugin took it. */
    AeResult (*open)(void* user, const char* absolutePath);
    void* user;
    /* AE_ASSET_KIND_* this editor entry creates/opens; 0 is reserved for extension-only external types. */
    uint32_t assetKind;
    /* Optional, size-checked: AE_ASSET_TYPE_HIDE_FROM_ADD keeps saved assets openable, but omits their creation menu. */
    uint64_t flags;
} AeAssetTypeDesc;

typedef struct AeAssetsService {
    AeServiceHeader header;

    /* Registers an asset type. AE_ERR_INVALID_ARGUMENT for a malformed extension or a missing callback, AE_ERR_BUSY
     * when the extension + asset kind pair is taken. The type goes away when the plugin unloads. */
    AeResult (*registerAssetType)(const AeHost* host, const AeAssetTypeDesc* type);

    /* Writes `data` as the payload of an envelope of `kind` at `absolutePath` (whole, or not at all). Only a file of
     * an asset type this plugin registered may be written: AE_ERR_DENIED for any other. */
    AeResult (*writeAssetFile)(const AeHost* host, const char* absolutePath, uint32_t kind, const uint8_t* data, uint32_t size);
    /* Minor version 2: register an already-written native asset owned by this plugin, inside the open project's
     * content root. The file is checked before registration. Does not create, move, or overwrite a file. */
    AeResult (*registerProjectAsset)(const AeHost* host, const char* absolutePath, uint32_t kind);
} AeAssetsService;

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* AE_ASSETS_H */
