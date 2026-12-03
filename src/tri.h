//
// Created by AmazingBuff on 2026/11/30.
//

#pragma once

#include "mesh.h"

#include <span>

namespace skyrim_face
{

struct TriAudit
{
    size_t vertices;
    size_t morphs;
    bool compared_faces;
    size_t checked_poses;
};

struct TriAuditOptions
{
    std::span<Vertex const> fitted;
    bool match_base;
};

[[nodiscard]] Result<TriAudit> audit_tri(
    std::filesystem::path const& path, Mesh const& head, TriAuditOptions options = {});

} // namespace skyrim_face
