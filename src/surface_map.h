//
// Created by AmazingBuff on 2026/11/27.
//

#pragma once

#include "fit.h"

namespace skyrim_face
{

[[nodiscard]] Result<SurfaceMap> read_surface_map(
    std::filesystem::path const& path, Mesh const& source, Mesh const& target);
[[nodiscard]] Result<void> write_surface_map(
    SurfaceMap const& mapping, Mesh const& source, Mesh const& target, std::filesystem::path const& path);

} // namespace skyrim_face
