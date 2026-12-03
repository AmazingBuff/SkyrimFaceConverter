//
// Created by AmazingBuff on 2026/11/27.
//

#pragma once

#include "mesh.h"

#include <NifFile.hpp>

#include <cstdint>
#include <memory>
#include <optional>
#include <span>

namespace skyrim_face
{

struct ShapeInfo
{
    uint32_t block;
    std::string name;
    std::string type;
    size_t vertices;
    size_t triangles;
};

struct NifMesh
{
    std::unique_ptr<nifly::NifFile> file;
    nifly::NiShape* shape;
    uint32_t block;
    Mesh mesh;
};

struct NifAudit
{
    size_t moved_vertices;
    size_t flipped_triangles;
    size_t collapsed_triangles;
    double max_displacement;
};

[[nodiscard]] Result<std::vector<ShapeInfo>> inspect_nif(std::filesystem::path const& path);
[[nodiscard]] Result<NifMesh> read_nif(std::filesystem::path const& path, std::optional<size_t> block);
[[nodiscard]] Result<NifAudit> audit_nif(NifMesh const& target, NifMesh const& candidate);
[[nodiscard]] Result<void> write_nif(
    NifMesh const& target, std::span<Vertex const> positions, std::filesystem::path const& path);

} // namespace skyrim_face
