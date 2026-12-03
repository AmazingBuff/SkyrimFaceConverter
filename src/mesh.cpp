//
// Created by AmazingBuff on 2026/11/27.
//

#include "mesh.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <iomanip>
#include <limits>
#include <locale>
#include <sstream>
#include <system_error>

namespace skyrim_face
{

namespace fs = std::filesystem;

namespace
{

struct PendingFile
{
    fs::path path;

    ~PendingFile()
    {
        std::error_code error;
        fs::remove(path, error);
        fs::remove(path.parent_path(), error);
    }
};

Result<size_t> obj_index(std::string_view token, size_t vertex_count)
{
    std::string_view const field = token.substr(0, token.find('/'));
    int64_t index = 0;
    std::from_chars_result const parsed = std::from_chars(field.data(), field.data() + field.size(), index);
    if (parsed.ec != std::errc{} || parsed.ptr != field.data() + field.size() || index == 0)
        return std::unexpected("invalid OBJ vertex index");
    if (index > 0)
        return static_cast<size_t>(index - 1);

    uint64_t const distance = static_cast<uint64_t>(-(index + 1)) + 1;
    if (distance > vertex_count)
        return std::unexpected("OBJ relative vertex index is out of range");
    return vertex_count - static_cast<size_t>(distance);
}

std::vector<Triangle> ordered_triangles(std::vector<Triangle> triangles)
{
    for (Triangle& triangle : triangles)
        std::rotate(triangle.begin(), std::ranges::min_element(triangle), triangle.end());
    std::ranges::sort(triangles);
    return triangles;
}

} // namespace

std::string path_text(fs::path const& path)
{
    std::u8string const utf8 = path.u8string();
    return {utf8.begin(), utf8.end()};
}

Result<size_t> read_index(std::string_view text)
{
    if (text.empty())
        return std::unexpected("missing index");

    size_t index = 0;
    std::from_chars_result const parsed = std::from_chars(text.data(), text.data() + text.size(), index);
    if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size())
        return std::unexpected("invalid nonnegative integer: " + std::string(text));
    return index;
}

Result<double> read_number(std::string_view text)
{
    if (text.empty())
        return std::unexpected("missing number");

    double number = 0.0;
    std::from_chars_result const parsed = std::from_chars(text.data(), text.data() + text.size(), number);
    if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size() || !std::isfinite(number))
        return std::unexpected("invalid finite number: " + std::string(text));
    return number;
}

Result<Mesh> read_obj(fs::path const& path)
{
    std::ifstream input(path);
    if (!input)
        return std::unexpected("cannot open OBJ: " + path_text(path));

    Mesh mesh;
    std::string line;
    size_t line_number = 0;
    while (std::getline(input, line))
    {
        ++line_number;
        size_t const comment = line.find('#');
        std::istringstream fields(line.substr(0, comment));
        fields.imbue(std::locale::classic());
        std::string type;
        fields >> type;
        if (type == "v")
        {
            Vertex vertex;
            if (!(fields >> vertex.x() >> vertex.y() >> vertex.z()) || !vertex.allFinite())
                return std::unexpected(path_text(path) + ':' + std::to_string(line_number) + ": invalid OBJ position");
            mesh.vertices.push_back(vertex);
        }
        else if (type == "f")
        {
            Triangle triangle;
            for (size_t& index : triangle)
            {
                std::string token;
                if (!(fields >> token))
                    return std::unexpected(path_text(path) + ':' + std::to_string(line_number) + ": expected a triangle");
                Result<size_t> const parsed = obj_index(token, mesh.vertices.size());
                if (!parsed)
                    return std::unexpected(path_text(path) + ':' + std::to_string(line_number) + ": " + parsed.error());
                index = *parsed;
            }
            std::string extra;
            if (fields >> extra)
                return std::unexpected(path_text(path) + ':' + std::to_string(line_number) + ": triangulate the OBJ before fitting");
            mesh.triangles.push_back(triangle);
        }
    }
    if (!input.eof())
        return std::unexpected("failed while reading OBJ: " + path_text(path));
    if (mesh.vertices.empty() || mesh.triangles.empty())
        return std::unexpected("OBJ contains no triangle mesh: " + path_text(path));

    for (Triangle const& triangle : mesh.triangles)
    {
        if (*std::ranges::max_element(triangle) >= mesh.vertices.size())
            return std::unexpected("OBJ face references a missing vertex: " + path_text(path));
    }
    return mesh;
}

Result<void> write_obj(Mesh const& mesh, fs::path const& path)
{
    return publish_file(path, [&mesh](fs::path const& temporary) -> Result<void>
    {
        std::ofstream output(temporary);
        if (!output)
            return std::unexpected("cannot create OBJ: " + path_text(temporary));
        output.imbue(std::locale::classic());
        output << std::setprecision(std::numeric_limits<double>::max_digits10);
        for (Vertex const& vertex : mesh.vertices)
            output << "v " << vertex.x() << ' ' << vertex.y() << ' ' << vertex.z() << '\n';
        for (Triangle const& face : mesh.triangles)
            output << "f " << face[0] + 1 << ' ' << face[1] + 1 << ' ' << face[2] + 1 << '\n';
        output.close();
        if (!output)
            return std::unexpected("failed while writing OBJ: " + path_text(temporary));
        return {};
    });
}

bool same_vertex_layout(Mesh const& left, Mesh const& right)
{
    return left.vertices.size() == right.vertices.size() && left.triangles.size() == right.triangles.size() &&
        ordered_triangles(left.triangles) == ordered_triangles(right.triangles);
}

Result<void> publish_file(fs::path const& path, std::function<Result<void>(fs::path const&)> const& write)
{
    fs::path directory = path;
    directory += ".partial";
    std::error_code error;
    if (!fs::create_directory(directory, error))
    {
        std::string const reason = error ? error.message() : "another write is pending";
        return std::unexpected("cannot prepare " + path_text(path) + ": " + reason);
    }
    PendingFile const temporary{directory / path.filename()};

    bool const exists = fs::exists(path, error);
    if (error)
        return std::unexpected("cannot check output path " + path_text(path) + ": " + error.message());
    if (exists)
        return std::unexpected("output already exists: " + path_text(path));

    Result<void> const written = write(temporary.path);
    if (!written)
        return written;
    fs::rename(temporary.path, path, error);
    if (error)
        return std::unexpected("cannot move completed output to " + path_text(path) + ": " + error.message());
    return {};
}

} // namespace skyrim_face
