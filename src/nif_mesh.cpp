//
// Created by AmazingBuff on 2026/11/27.
//

#include "nif_mesh.h"

#include <Eigen/Geometry>

#include <algorithm>
#include <fstream>
#include <limits>
#include <sstream>

namespace skyrim_face
{

namespace fs = std::filesystem;

namespace
{

constexpr nifly::NifSaveOptions Save_Options{.optimize = false, .sortBlocks = false};

Result<std::unique_ptr<nifly::NifFile>> open_nif(fs::path const& path)
{
    std::unique_ptr<nifly::NifFile> file = std::make_unique<nifly::NifFile>();
    int const status = file->Load(path);
    if (status != 0 || !file->IsValid())
        return std::unexpected("cannot read NIF (nifly status " + std::to_string(status) + "): " + path_text(path));
    if (!file->GetHeader().GetVersion().IsSSE())
        return std::unexpected("expected Skyrim SE/AE NIF version 20.2.0.7, stream 100: " + path_text(path));
    return file;
}

Result<Mesh> read_shape(nifly::NifFile const& file, nifly::NiShape& shape)
{
    std::vector<nifly::Vector3> positions;
    std::vector<nifly::Triangle> triangles;
    if (!file.GetVertsForShape(&shape, positions) || !shape.GetTriangles(triangles) || positions.empty() || triangles.empty())
        return std::unexpected("shape has no readable triangle mesh: " + shape.name.get());

    Mesh mesh;
    mesh.vertices.reserve(positions.size());
    mesh.triangles.reserve(triangles.size());
    for (nifly::Vector3 const& position : positions)
    {
        Vertex const vertex(position.x, position.y, position.z);
        if (!vertex.allFinite())
            return std::unexpected("NIF has a non-finite position in " + shape.name.get());
        mesh.vertices.push_back(vertex);
    }
    for (nifly::Triangle const& triangle : triangles)
    {
        if (std::max({triangle.p1, triangle.p2, triangle.p3}) >= positions.size())
            return std::unexpected("NIF triangle index out of range in " + shape.name.get());
        mesh.triangles.push_back({triangle.p1, triangle.p2, triangle.p3});
    }
    return mesh;
}

void replace_geometry(nifly::NifFile& file, nifly::NiShape& shape, std::vector<nifly::Vector3> const& positions)
{
    file.SetVertsForShape(&shape, positions);
    if (nifly::NiGeometryData* data = file.GetGeometryData(&shape))
        data->UpdateBounds();
    else
        shape.UpdateBounds();
    if (shape.HasNormals())
        file.CalcNormalsForShape(&shape);
    if (shape.HasTangents())
        file.CalcTangentsForShape(&shape);
}

Result<std::string> normalized_nif(NifMesh const& model, std::vector<nifly::Vector3> const& positions)
{
    nifly::NifFile copy = *model.file;
    nifly::NiShape& shape = *copy.GetHeader().GetBlock<nifly::NiShape>(model.block);
    replace_geometry(copy, shape, positions);

    std::ostringstream output(std::ios::binary | std::ios::out);
    if (copy.Save(output, Save_Options) != 0 || !output)
        return std::unexpected("cannot serialize NIF metadata for comparison");
    return std::move(output).str();
}

Vertex normal_at(Mesh const& mesh, Triangle const& triangle)
{
    Vertex const& origin = mesh.vertices[triangle[0]];
    return (mesh.vertices[triangle[1]] - origin).cross(mesh.vertices[triangle[2]] - origin);
}

} // namespace

Result<std::vector<ShapeInfo>> inspect_nif(fs::path const& path)
{
    Result<std::unique_ptr<nifly::NifFile>> const file = open_nif(path);
    if (!file)
        return std::unexpected(file.error());

    std::vector<ShapeInfo> shapes;
    for (nifly::NiShape* shape : (*file)->GetShapes())
        shapes.push_back({(*file)->GetBlockID(shape), shape->name.get(), shape->GetBlockName(), shape->GetNumVertices(), shape->GetNumTriangles()});
    return shapes;
}

Result<NifMesh> read_nif(fs::path const& path, std::optional<size_t> block)
{
    Result<std::unique_ptr<nifly::NifFile>> file = open_nif(path);
    if (!file)
        return std::unexpected(file.error());

    std::vector<nifly::NiShape*> const shapes = (*file)->GetShapes();
    nifly::NiShape* selected = nullptr;
    if (block)
    {
        std::vector<nifly::NiShape*>::const_iterator const it = std::ranges::find_if(shapes, [&file, block](nifly::NiShape* shape)
        {
            return (*file)->GetBlockID(shape) == *block;
        });
        if (it == shapes.end())
            return std::unexpected("no mesh shape at block " + std::to_string(*block) + " in " + path_text(path));
        selected = *it;
    }
    else if (shapes.size() == 1)
        selected = shapes.front();
    else
        return std::unexpected("expected one mesh shape, found " + std::to_string(shapes.size()) +
            " in " + path_text(path) + "; use inspect and select the head block explicitly");

    Result<Mesh> mesh = read_shape(**file, *selected);
    if (!mesh)
        return std::unexpected(mesh.error() + " in " + path_text(path));
    uint32_t const selected_block = (*file)->GetBlockID(selected);
    return NifMesh{std::move(*file), selected, selected_block, std::move(*mesh)};
}

Result<NifAudit> audit_nif(NifMesh const& target, NifMesh const& candidate)
{
    if (target.block != candidate.block || target.mesh.vertices.size() != candidate.mesh.vertices.size() ||
        target.mesh.triangles != candidate.mesh.triangles)
        return std::unexpected("converted NIF differs from the target head's vertex layout or triangle order");

    for (nifly::NiShape* shape : target.file->GetShapes())
    {
        uint32_t const block = target.file->GetBlockID(shape);
        if (block == target.block)
            continue;

        nifly::NiShape* const other = candidate.file->GetHeader().GetBlock<nifly::NiShape>(block);
        std::vector<nifly::Vector3> expected;
        std::vector<nifly::Vector3> actual;
        if (!other || target.file->GetVertsForShape(shape, expected) != candidate.file->GetVertsForShape(other, actual) ||
            expected != actual)
            return std::unexpected("a non-head shape changed at block " + std::to_string(block));
    }

    std::vector<nifly::Vector3> neutral;
    if (!target.file->GetVertsForShape(target.shape, neutral))
        return std::unexpected("cannot read target head positions for verification");
    Result<std::string> const reference = normalized_nif(target, neutral);
    Result<std::string> const output = normalized_nif(candidate, neutral);
    if (!reference || !output)
        return std::unexpected(reference ? output.error() : reference.error());
    if (*reference != *output)
        return std::unexpected("converted NIF has changes outside the selected head geometry (check nodes, UVs, skin, and material)");

    NifAudit audit{};
    for (size_t index = 0; index < target.mesh.vertices.size(); ++index)
    {
        double const displacement = (target.mesh.vertices[index] - candidate.mesh.vertices[index]).norm();
        audit.moved_vertices += displacement > 0.0;
        audit.max_displacement = std::max(audit.max_displacement, displacement);
    }
    for (Triangle const& face : target.mesh.triangles)
    {
        Vertex const normal = normal_at(target.mesh, face);
        if (normal.squaredNorm() == 0.0)
            continue;
        Vertex const updated = normal_at(candidate.mesh, face);
        if (updated.squaredNorm() == 0.0)
            ++audit.collapsed_triangles;
        else if (normal.dot(updated) <= 0.0)
            ++audit.flipped_triangles;
    }
    return audit;
}

Result<void> write_nif(NifMesh const& target, std::span<Vertex const> positions, fs::path const& path)
{
    std::vector<nifly::Vector3> vertices;
    vertices.reserve(positions.size());
    bool changed = false;
    for (size_t index = 0; index < positions.size(); ++index)
    {
        Vertex const& position = positions[index];
        if (!position.allFinite() || position.cwiseAbs().maxCoeff() > std::numeric_limits<float>::max())
            return std::unexpected("fitted position cannot be stored in NIF");

        Eigen::Vector3f const packed = position.cast<float>();
        changed = changed || packed != target.mesh.vertices[index].cast<float>();
        vertices.emplace_back(packed.x(), packed.y(), packed.z());
    }

    return publish_file(path, [&target, &vertices, changed](fs::path const& temporary) -> Result<void>
    {
        nifly::NifFile working = *target.file;
        if (changed)
        {
            nifly::NiShape& shape = *working.GetHeader().GetBlock<nifly::NiShape>(target.block);
            replace_geometry(working, shape, vertices);
        }

        std::ofstream output(temporary, std::ios::binary);
        int const status = working.Save(output, Save_Options);
        output.close();
        if (status != 0 || !output)
            return std::unexpected("cannot save NIF: " + path_text(temporary));

        Result<NifMesh> const saved = read_nif(temporary, target.block);
        if (!saved)
            return std::unexpected("cannot read back the converted NIF: " + saved.error());
        Result<NifAudit> const audit = audit_nif(target, *saved);
        if (!audit)
            return std::unexpected(audit.error());
        if (audit->flipped_triangles != 0 || audit->collapsed_triangles != 0)
            return std::unexpected("converted NIF would add flipped or collapsed triangles; refine the alignment or weights");

        for (size_t index = 0; index < vertices.size(); ++index)
        {
            nifly::Vector3 const& expected = vertices[index];
            Vertex const round_trip(expected.x, expected.y, expected.z);
            if (saved->mesh.vertices[index] != round_trip)
                return std::unexpected("NIF writer did not preserve the written position at vertex " + std::to_string(index));
        }
        return {};
    });
}

} // namespace skyrim_face
