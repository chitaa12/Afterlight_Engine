// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#pragma once

#include <cstddef>
#include <filesystem>
#include <vector>

namespace AE::Asset {
/// Read only the geometry/rig portion of a mesh. Embedded takes are separate lazy assets.
[[nodiscard]] bool ReadModelGeometryPayload(const std::filesystem::path& model, std::vector<std::byte>& geometry);
} // namespace AE::Asset
