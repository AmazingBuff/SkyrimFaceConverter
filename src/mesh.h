//
// Created by AmazingBuff on 2026/11/27.
//

#pragma once

#include <bit>

#include <Eigen/Core>

#include <array>
#include <cstddef>
#include <expected>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace skyrim_face
{

template <class T>
using Result = std::expected<T, std::string>;

using Vertex = Eigen::Vector3d;
using Triangle = std::array<size_t, 3>;

struct Mesh
{
    std::vector<Vertex> vertices;
    std::vector<Triangle> triangles;
};

[[nodiscard]] std::string path_text(std::filesystem::path const& path);
[[nodiscard]] Result<size_t> read_index(std::string_view text);
[[nodiscard]] Result<double> read_number(std::string_view text);
[[nodiscard]] Result<Mesh> read_obj(std::filesystem::path const& path);
[[nodiscard]] Result<void> write_obj(Mesh const& mesh, std::filesystem::path const& path);
[[nodiscard]] bool same_vertex_layout(Mesh const& left, Mesh const& right);
[[nodiscard]] Result<void> publish_file(
    std::filesystem::path const& path,
    std::function<Result<void>(std::filesystem::path const&)> const& write);

} // namespace skyrim_face
