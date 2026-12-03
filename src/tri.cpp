//
// Created by AmazingBuff on 2026/11/30.
//

#include "tri.h"

#include <Eigen/Geometry>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <limits>

namespace skyrim_face
{

namespace
{

class TriReader
{
public:
    explicit TriReader(std::filesystem::path const& path) : m_stream(path, std::ios::binary), m_remaining(0)
    {
        if (m_stream.seekg(0, std::ios::end))
            m_remaining = static_cast<uint64_t>(m_stream.tellg());
        m_stream.seekg(0);
    }

    bool read(char* output, size_t size)
    {
        if (size > m_remaining || !m_stream.read(output, static_cast<std::streamsize>(size)))
            return false;
        m_remaining -= size;
        return true;
    }

    bool count(uint32_t& value)
    {
        return little_endian(value) && value <= static_cast<uint32_t>(std::numeric_limits<int32_t>::max());
    }

    template<class T>
    bool little_endian(T& value)
    {
        std::array<char, sizeof(T)> bytes{};
        if (!read(bytes.data(), bytes.size()))
            return false;
        if constexpr (std::endian::native != std::endian::little)
            std::ranges::reverse(bytes);
        value = std::bit_cast<T>(bytes);
        return true;
    }

    bool skip(uint64_t size)
    {
        if (size > m_remaining || !m_stream.seekg(static_cast<std::streamoff>(size), std::ios::cur))
            return false;
        m_remaining -= size;
        return true;
    }

    bool skip_label()
    {
        uint32_t length = 0;
        return count(length) && skip(length);
    }

    bool read_label(std::string& label)
    {
        uint32_t length = 0;
        if (!count(length) || length > m_remaining)
            return false;
        label.resize(std::min<uint32_t>(length, 160));
        if (!read(label.data(), label.size()) || !skip(length - label.size()))
            return false;
        size_t const terminator = label.find('\0');
        if (terminator != std::string::npos)
            label.resize(terminator);
        return true;
    }

    bool read_position(Vertex& position)
    {
        for (Eigen::Index axis = 0; axis < 3; ++axis)
        {
            float value = 0.0f;
            if (!little_endian(value) || !std::isfinite(value))
                return false;
            position[axis] = value;
        }
        return true;
    }

    [[nodiscard]] uint64_t remaining() const { return m_remaining; }

private:
    std::ifstream m_stream;
    uint64_t m_remaining;
};

void order_faces(std::vector<Triangle>& triangles)
{
    for (Triangle& triangle : triangles)
        std::ranges::sort(triangle);
    std::ranges::sort(triangles);
}

bool matches_base_positions(Mesh const& head, std::span<Vertex const> base)
{
    Eigen::AlignedBox3d bounds;
    Vertex origin_offset = Vertex::Zero();
    for (size_t index = 0; index < base.size(); ++index)
        origin_offset += head.vertices[index] - base[index];
    origin_offset /= static_cast<double>(base.size());

    double sum_squared = 0.0;
    double maximum_squared = 0.0;
    for (size_t index = 0; index < base.size(); ++index)
    {
        bounds.extend(head.vertices[index]);
        double const distance = (head.vertices[index] - base[index] - origin_offset).squaredNorm();
        sum_squared += distance;
        maximum_squared = std::max(maximum_squared, distance);
    }
    // Head Part NIFs and TRIs can store the same head at different origins, with small seam adjustments.
    double const diagonal_squared = bounds.diagonal().squaredNorm();
    return diagonal_squared > 0.0 && maximum_squared <= 0.005 * 0.005 * diagonal_squared &&
        sum_squared <= static_cast<double>(base.size()) * 0.001 * 0.001 * diagonal_squared;
}

Result<size_t> check_morph(Mesh const& head, std::span<Vertex const> fitted,
    std::span<Vertex const> delta, std::string const& name)
{
    if (std::ranges::all_of(delta, [](Vertex const& value) { return value.isZero(0.0); }))
        return 0;

    constexpr std::array<float, 4> s_weights{0.25f, 0.50f, 0.75f, 1.0f};
    std::vector<Vertex> reference_pose(delta.size());
    std::vector<Vertex> fitted_pose(delta.size());
    for (float const weight : s_weights)
    {
        for (size_t index = 0; index < delta.size(); ++index)
        {
            Eigen::Vector3f const displacement = weight * delta[index].cast<float>();
            Eigen::Vector3f const reference = head.vertices[index].cast<float>() + displacement;
            Eigen::Vector3f const converted = fitted[index].cast<float>() + displacement;
            if (!reference.allFinite() || !converted.allFinite())
                return std::unexpected("TRI morph '" + name + "' produces a non-finite vertex");
            reference_pose[index] = reference.cast<double>();
            fitted_pose[index] = converted.cast<double>();
        }
        for (size_t index = 0; index < head.triangles.size(); ++index)
        {
            auto const [a, b, c] = head.triangles[index];
            Vertex const normal = (reference_pose[b] - reference_pose[a]).cross(reference_pose[c] - reference_pose[a]);
            if (normal.isZero(0.0))
                continue;
            Vertex const updated = (fitted_pose[b] - fitted_pose[a]).cross(fitted_pose[c] - fitted_pose[a]);
            if (normal.dot(updated) <= 0.0)
                return std::unexpected("TRI morph '" + name + "' at " +
                    std::to_string(static_cast<int>(100 * weight)) + "% adds a flipped or collapsed triangle (" +
                    std::to_string(index) + ")");
        }
    }
    return s_weights.size();
}

} // namespace

Result<TriAudit> audit_tri(std::filesystem::path const& path, Mesh const& head, TriAuditOptions options)
{
    TriReader input(path);
    std::array<char, 8> magic{};
    if (!input.read(magic.data(), magic.size()) || std::string_view(magic.data(), magic.size()) != "FRTRI003")
        return std::unexpected("expected a Skyrim FaceGen FRTRI003 file: " + path_text(path));

    std::array<uint32_t, 10> fields{};
    for (uint32_t& field : fields)
        if (!input.count(field))
            return std::unexpected("invalid TRI header: " + path_text(path));

    auto const [vertices, triangles, quads, vertex_labels, surface_labels, uv_count, extension,
        difference_morphs, static_morphs, static_vertices] = fields;
    if (vertices != head.vertices.size())
        return std::unexpected("TRI has " + std::to_string(vertices) + " vertices but target head has " + std::to_string(head.vertices.size()));
    bool const check_poses = !options.fitted.empty();
    if (check_poses && options.fitted.size() != vertices)
        return std::unexpected("fitted vertex count does not match the TRI");
    if (!input.skip(16) || 12ull * (static_cast<uint64_t>(vertices) + static_vertices) > input.remaining())
        return std::unexpected("truncated TRI positions: " + path_text(path));

    std::vector<Vertex> base;
    std::vector<Vertex> stat_positions;
    if (options.match_base || (check_poses && static_morphs != 0))
    {
        base.resize(vertices);
        for (Vertex& position : base)
            if (!input.read_position(position))
                return std::unexpected("invalid TRI base position: " + path_text(path));
    }
    else if (!input.skip(12ull * vertices))
        return std::unexpected("truncated TRI base positions: " + path_text(path));

    if (check_poses && static_morphs != 0)
    {
        if (static_vertices > static_cast<uint64_t>(static_morphs) * vertices)
            return std::unexpected("TRI stat morph vertex count exceeds its possible indices: " + path_text(path));
        stat_positions.resize(static_vertices);
        for (Vertex& position : stat_positions)
            if (!input.read_position(position))
                return std::unexpected("invalid TRI stat morph position: " + path_text(path));
    }
    else if (!input.skip(12ull * static_vertices))
        return std::unexpected("truncated TRI stat morph positions: " + path_text(path));

    bool const compared_faces = quads == 0 && triangles != 0;
    if (compared_faces && triangles != head.triangles.size())
        return std::unexpected("TRI triangle count does not match the target head");
    std::vector<Triangle> layout;
    if (compared_faces)
        layout.reserve(triangles);
    uint64_t const polygon_indices = 3ull * triangles + 4ull * quads;
    if (polygon_indices * 4ull > input.remaining())
        return std::unexpected("truncated TRI polygons: " + path_text(path));
    for (uint64_t index = 0; index < polygon_indices;)
    {
        Triangle face{};
        size_t const corners = index < 3ull * triangles ? 3 : 4;
        for (size_t corner = 0; corner < corners; ++corner, ++index)
        {
            uint32_t vertex = 0;
            if (!input.count(vertex) || vertex >= vertices)
                return std::unexpected("invalid TRI polygon index: " + path_text(path));
            if (compared_faces)
                face[corner] = vertex;
        }
        if (compared_faces)
            layout.push_back(face);
    }

    if (options.match_base)
    {
        if (!compared_faces)
            return std::unexpected("the base TRI must contain the head's triangulated layout: " + path_text(path));
        if (!matches_base_positions(head, base))
            return std::unexpected("target positions differ from the TRI base; use the neutral Head Part NIF from the same installation");
    }

    if (compared_faces)
    {
        std::vector<Triangle> target_faces = head.triangles;
        order_faces(layout);
        order_faces(target_faces);
        if (layout != target_faces)
            return std::unexpected("TRI triangle indices do not match the target head");
    }

    for (uint32_t label = 0; label < vertex_labels; ++label)
        if (!input.skip(4) || !input.skip_label())
            return std::unexpected("truncated TRI vertex labels: " + path_text(path));
    for (uint32_t label = 0; label < surface_labels; ++label)
        if (!input.skip(16) || !input.skip_label())
            return std::unexpected("truncated TRI surface labels: " + path_text(path));
    if ((extension & 1u) != 0 && !input.skip(uv_count == 0 ? 8ull * vertices : 8ull * uv_count + 4ull * polygon_indices))
        return std::unexpected("truncated TRI UVs: " + path_text(path));

    std::vector<Vertex> delta;
    if (check_poses)
        delta.resize(vertices);
    size_t checked_poses = 0;
    std::string name;
    for (uint32_t morph = 0; morph < difference_morphs; ++morph)
    {
        float scale = 0.0f;
        if (!input.read_label(name) || !input.little_endian(scale) || !std::isfinite(scale))
            return std::unexpected("invalid TRI difference morph header: " + path_text(path));
        if (!check_poses)
        {
            if (!input.skip(6ull * vertices))
                return std::unexpected("truncated TRI difference morph: " + path_text(path));
            continue;
        }

        for (Vertex& value : delta)
        {
            for (Eigen::Index axis = 0; axis < 3; ++axis)
            {
                int16_t component = 0;
                if (!input.little_endian(component))
                    return std::unexpected("truncated TRI difference morph: " + path_text(path));
                value[axis] = scale * static_cast<float>(component);
            }
        }
        Result<size_t> const poses = check_morph(head, options.fitted, delta, name);
        if (!poses)
            return std::unexpected(poses.error() + " in " + path_text(path));
        checked_poses += *poses;
    }

    uint64_t static_count = 0;
    std::vector<bool> used(check_poses && static_morphs != 0 ? vertices : 0);
    for (uint32_t morph = 0; morph < static_morphs; ++morph)
    {
        uint32_t affected = 0;
        if (!input.read_label(name) || !input.count(affected) || affected > vertices ||
            static_count + affected > static_vertices || 4ull * affected > input.remaining())
            return std::unexpected("invalid TRI stat morph record: " + path_text(path));
        if (check_poses)
        {
            std::ranges::fill(delta, Vertex::Zero());
            std::fill(used.begin(), used.end(), false);
        }
        for (uint32_t point = 0; point < affected; ++point)
        {
            uint32_t index = 0;
            if (!input.count(index) || index >= vertices)
                return std::unexpected("invalid TRI stat morph index: " + path_text(path));
            if (check_poses)
            {
                if (used[index])
                    return std::unexpected("duplicate TRI stat morph index: " + path_text(path));
                used[index] = true;
                delta[index] = stat_positions[static_cast<size_t>(static_count) + point] - base[index];
            }
        }
        static_count += affected;
        if (check_poses)
        {
            Result<size_t> const poses = check_morph(head, options.fitted, delta, name);
            if (!poses)
                return std::unexpected(poses.error() + " in " + path_text(path));
            checked_poses += *poses;
        }
    }
    if (static_count != static_vertices)
        return std::unexpected("TRI static morph vertex count is inconsistent: " + path_text(path));
    if (check_poses && checked_poses == 0)
        return std::unexpected("TRI contains no nonzero morphs to verify: " + path_text(path));
    return TriAudit{vertices, static_cast<size_t>(difference_morphs) + static_morphs, compared_faces, checked_poses};
}

} // namespace skyrim_face
