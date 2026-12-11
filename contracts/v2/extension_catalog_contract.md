# Afterlight Extension Catalog Contract v1

The public extension catalog is UTF-8 JSON served from an HTTPS URL configured by the Hub or editor. It is data only: the catalog never executes code and never grants a plugin capability.

```json
{
  "format": "aeextensioncatalog",
  "schemaVersion": 1,
  "extensions": [
    {
      "id": "ae.animation.fbx",
      "displayName": "FBX Animation Importer",
      "description": "Imports skeletal animation clips.",
      "category": "Animation",
      "version": "1.2.0",
      "minimumEngineVersion": "1.0.0",
      "author": "Westward Studio",
      "homepage": "https://example.org/fbx-importer",
      "packages": [
        {
          "platform": "android-arm64-v8a",
          "url": "https://cdn.example.org/fbx-android.aepkg",
          "sha256": "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
          "bytes": 1048576
        },
        {
          "platform": "android-x86_64",
          "url": "https://cdn.example.org/fbx-android-x86_64.aepkg",
          "sha256": "dddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddd",
          "bytes": 1048576
        },
        {
          "platform": "windows",
          "url": "https://cdn.example.org/fbx-windows.aepkg",
          "sha256": "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb",
          "bytes": 2097152
        },
        {
          "platform": "linux",
          "url": "https://cdn.example.org/fbx-linux.aepkg",
          "sha256": "cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc",
          "bytes": 2097152
        }
      ]
    }
  ]
}
```

## Validation rules

- The envelope format and schema version must match exactly.
- Catalog response is limited to 2 MiB and 512 extension entries.
- IDs use lowercase letters, digits, dot, dash and underscore, up to 64 bytes.
- Display names and versions are required; all metadata strings are bounded and NUL-free.
- Package URLs and optional homepages must use HTTPS. Credentials are never sent.
- A package requires a 64-character SHA-256 hex digest and a size from 1 byte to 2 GiB.
- Duplicate package entries for one platform are ignored after the first valid entry.
- Only entries with a valid package for the running platform are returned.
- Invalid entries are skipped; an invalid catalog envelope fails closed.

## Package installation boundary

Catalog discovery and package installation are separate operations. The installer accepts only package metadata present in the selected catalog listing. It enforces the exact catalog-declared download size, verifies SHA-256, extracts into a bounded staging directory, rejects symbolic links and nested/multiple plugin descriptors, validates the plugin ID/version/platform library, and checks Android ELF class, endianness and CPU ABI before publication. Replacement uses a staging swap and restores the previous directory if publication fails. The download runs on a cancellable worker thread and sends no credentials.

The supported platform identifiers are `android-arm64-v8a`, `android-x86_64`, `windows`, and `linux`. The catalog parser accepts an explicit platform string so tests and future targets do not depend on host detection.
