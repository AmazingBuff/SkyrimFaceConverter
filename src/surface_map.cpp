//
// Created by AmazingBuff on 2026/11/27.
//

#include "surface_map.h"

#include <cmath>
#include <cstdint>
#include <fstream>
#include <iomanip>
#include <limits>
#include <locale>

namespace skyrim_face
{

namespace
{

constexpr std::string_view Map_Magic = "SkyrimFaceMap";
constexpr int Map_Version = 3;
constexpr double Barycentric_Error = 1e-7;

uint64_t mesh_fingerprint(Mesh const& mesh)
{
    uint64_t hash = 14695981039346656037ull;
    auto const add = [&hash](uint64_t value)
    {
        for (int shift = 0; shift < 64; shift += 8)
        {
            hash ^= (value >> shift) & 0xffu;
            hash *= 1099511628211ull;
        }
    };

    add(mesh.vertices.size());
    for (Vertex const& vertex : mesh.vertices)
        for (double coordinate : {vertex.x(), vertex.y(), vertex.z()})
            add(std::bit_cast<uint64_t>(coordinate == 0.0 ? 0.0 : coordinate));
    add(mesh.triangles.size());
    for (Triangle const& triangle : mesh.triangles)
        for (size_t index : triangle)
            add(index);
    return hash;
}

} // namespace

Result<SurfaceMap> read_surface_map(std::filesystem::path const& path, Mesh const& source, Mesh const& target)
{
    std::ifstream input(path);
    if (!input)
        return std::unexpected("cannot open surface map: " + path_text(path));
    input.imbue(std::locale::classic());

    std::string magic;
    int version = 0;
    if (!(input >> magic >> version) || magic != Map_Magic || version < 1 || version > Map_Version)
        return std::unexpected("invalid surface map format: " + path_text(path));
    uint64_t source_hash = 0;
    uint64_t target_hash = 0;
    if (!(input >> std::hex >> source_hash >> target_hash >> std::dec) ||
        source_hash != mesh_fingerprint(source) || target_hash != mesh_fingerprint(target))
        return std::unexpected("surface map requires the exact source reference and target meshes");

    SurfaceMap mapping{Eigen::Affine3d::Identity(), {}, 0};
    if (!(input >> mapping.skipped) || mapping.skipped > target.vertices.size())
        return std::unexpected("invalid surface map rejection count");
    for (Eigen::Index row = 0; row < 3; ++row)
    {
        for (Eigen::Index column = 0; column < 4; ++column)
        {
            if (!(input >> mapping.alignment.matrix()(row, column)))
                return std::unexpected("invalid surface map alignment matrix");
        }
    }
    if (!mapping.alignment.matrix().allFinite() || !(mapping.alignment.linear().determinant() > 0.0))
        return std::unexpected("invalid surface map alignment matrix");

    size_t matched = 0;
    mapping.samples.reserve(target.vertices.size());
    for (size_t index = 0; index < target.vertices.size(); ++index)
    {
        SurfaceSample sample{0, 0.0, Vertex::Zero(), 1.0, Vertex::Zero()};
        if (!(input >> sample.triangle >> sample.influence >> sample.barycentric.x() >> sample.barycentric.y() >> sample.barycentric.z()) ||
            sample.triangle >= source.triangles.size() || !(sample.influence >= 0.0 && sample.influence <= 1.0) || !sample.barycentric.allFinite())
            return std::unexpected("invalid surface map sample at target vertex " + std::to_string(index));
        if (version >= 2 &&
            (!(input >> sample.projection_fraction >> sample.landmark_offset.x() >> sample.landmark_offset.y() >> sample.landmark_offset.z()) ||
                !(sample.projection_fraction >= 0.0 && sample.projection_fraction <= 1.0) || !sample.landmark_offset.allFinite()))
            return std::unexpected("invalid surface map landmark field at target vertex " + std::to_string(index));
        if (version >= 3 &&
            (!(input >> sample.boundary_blend >> sample.boundary_offset.x() >> sample.boundary_offset.y() >> sample.boundary_offset.z()) ||
                !(sample.boundary_blend >= 0.0 && sample.boundary_blend <= 1.0) || !sample.boundary_offset.allFinite()))
            return std::unexpected("invalid surface map boundary field at target vertex " + std::to_string(index));
        if (sample.influence > 0.0 && sample.projection_fraction > 0.0 && (sample.barycentric.minCoeff() < -Barycentric_Error ||
            std::abs(sample.barycentric.sum() - 1.0) > Barycentric_Error))
            return std::unexpected("invalid surface map barycentric weights at target vertex " + std::to_string(index));
        matched += sample.influence > 0.0;
        mapping.samples.push_back(sample);
    }
    std::string extra;
    if (input >> extra || !input.eof() || matched == 0 || mapping.skipped > target.vertices.size() - matched)
        return std::unexpected("invalid surface map sample count or trailing data");

    return mapping;
}

Result<void> write_surface_map(SurfaceMap const& mapping, Mesh const& source, Mesh const& target, std::filesystem::path const& path)
{
    return publish_file(path, [&mapping, &source, &target](std::filesystem::path const& temporary) -> Result<void>
    {
        std::ofstream output(temporary);
        output.imbue(std::locale::classic());
        output << Map_Magic << ' ' << Map_Version << '\n' << std::hex << mesh_fingerprint(source) << ' '
            << mesh_fingerprint(target) << std::dec << '\n' << mapping.skipped << '\n';
        output << std::setprecision(std::numeric_limits<double>::max_digits10);
        for (Eigen::Index row = 0; row < 3; ++row)
        {
            output << mapping.alignment.matrix()(row, 0) << ' ' << mapping.alignment.matrix()(row, 1) << ' '
                << mapping.alignment.matrix()(row, 2) << ' ' << mapping.alignment.matrix()(row, 3) << '\n';
        }
        for (SurfaceSample const& sample : mapping.samples)
        {
            output << sample.triangle << ' ' << sample.influence << ' ' << sample.barycentric.x() << ' '
                << sample.barycentric.y() << ' ' << sample.barycentric.z() << ' ' << sample.projection_fraction << ' '
                << sample.landmark_offset.x() << ' ' << sample.landmark_offset.y() << ' ' << sample.landmark_offset.z() << ' '
                << sample.boundary_blend << ' ' << sample.boundary_offset.x() << ' '
                << sample.boundary_offset.y() << ' ' << sample.boundary_offset.z() << '\n';
        }
        output.close();
        if (!output)
            return std::unexpected("cannot write surface map: " + path_text(temporary));
        Result<SurfaceMap> const read_back = read_surface_map(temporary, source, target);
        if (!read_back)
            return std::unexpected(read_back.error());
        return {};
    });
}

} // namespace skyrim_face
