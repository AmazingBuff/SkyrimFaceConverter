//
// Created by AmazingBuff on 2026/11/27.
//

#include "fit.h"
#include "mesh.h"
#include "nif_mesh.h"
#include "surface_map.h"
#include "tri.h"

#include <algorithm>
#include <array>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>
#include <utility>

namespace skyrim_face
{

namespace fs = std::filesystem;

namespace
{

constexpr std::string_view Usage = R"(Skyrim Face Converter (Skyrim SE/AE)

  skyrim-face inspect <input.nif>
  skyrim-face extract <input.nif> <output.obj> [--shape <block>]
  skyrim-face verify <target.nif> <output.nif> [--shape <block>] [--weights <file>] [--tri <file.tri>]
                [--base-tri <file.tri>] [--morph-tri <file.tri>]
  skyrim-face copy <source.obj|source.nif> <target.nif> <output.nif>
              [--source-shape <block>] [--target-shape <block>] [--base-tri <file.tri>]
  skyrim-face fit <source.obj|source.nif> <target.nif> <output.nif>
              [--source-shape <block>] [--target-shape <block>]
              [--landmarks <file>] [--weights <file>] [--max-distance <units>] [--lock-boundary]
              [--neutral <neutral.obj|neutral.nif>] [--neutral-shape <block>] [--mapping <file.sfmap>]
              [--base-tri <file.tri>]
  skyrim-face map <reference.obj|reference.nif> <target.nif> <output.sfmap>
              [--source-shape <block>] [--target-shape <block>]
              [--landmarks <file>] [--weights <file>] [--max-distance <units>] [--lock-boundary]

Landmarks are pairs of zero-based source and target vertex indices.
An optional third field, mouth, identifies a landmark for lip fitting.
Weights are zero-based target vertex indices and weights in [0, 1].
With --neutral, fit transfers the source sculpt's displacement.
--base-tri checks the neutral target against its matching base TRI and samples the morphs.
On verify, --morph-tri samples an additional TRI such as CharGen or race morphs.
)";

using Options = std::map<std::string, fs::path, std::less<>>;
using Row = std::array<std::string, 3>;

enum class Conversion : uint8_t
{
    e_copy,
    e_fit,
    e_map,
};

Result<Options> read_options(std::span<fs::path const> arguments, std::span<std::string_view const> allowed)
{
    Options options;
    for (size_t i = 0; i < arguments.size(); ++i)
    {
        std::string const key = path_text(arguments[i]);
        if (std::ranges::find(allowed, key) == allowed.end())
            return std::unexpected("unknown option: " + key);
        fs::path value;
        if (key != "--lock-boundary")
        {
            if (++i == arguments.size() || arguments[i].empty())
                return std::unexpected("missing value for " + key);
            value = arguments[i];
        }
        if (!options.emplace(key, std::move(value)).second)
            return std::unexpected("duplicate option: " + key);
    }
    return options;
}

Result<std::optional<size_t>> shape_option(Options const& options, std::string_view name)
{
    Options::const_iterator const value = options.find(name);
    if (value == options.end())
        return std::optional<size_t>{};

    Result<size_t> const index = read_index(path_text(value->second));
    if (!index)
        return std::unexpected(std::string(name) + ": " + index.error());
    return std::optional<size_t>(*index);
}

Result<std::vector<Row>> read_rows(fs::path const& path, bool allow_label = false)
{
    std::ifstream stream(path);
    if (!stream)
        return std::unexpected("cannot open " + path_text(path));

    std::vector<Row> rows;
    size_t line_number = 0;
    std::string line;
    while (std::getline(stream, line))
    {
        ++line_number;
        std::istringstream fields(line.substr(0, line.find('#')));
        Row row;
        if (!(fields >> row[0]))
            continue;
        if (!(fields >> row[1]))
            return std::unexpected(path_text(path) + ':' + std::to_string(line_number) + ": expected two fields");
        if (allow_label)
            fields >> row[2];
        std::string extra;
        if (fields >> extra)
            return std::unexpected(path_text(path) + ':' + std::to_string(line_number) +
                (allow_label ? ": expected two indices and an optional label" : ": expected two fields"));
        rows.push_back(std::move(row));
    }
    if (!stream.eof())
        return std::unexpected("failed while reading " + path_text(path));
    if (rows.empty())
        return std::unexpected("no pairs in " + path_text(path));
    return rows;
}

Result<std::vector<Landmark>> read_landmarks(fs::path const& path, size_t source_size, size_t target_size)
{
    Result<std::vector<Row>> const rows = read_rows(path, true);
    if (!rows)
        return std::unexpected(rows.error());

    std::vector<Landmark> pairs;
    std::vector<bool> used_source(source_size);
    std::vector<bool> used_target(target_size);
    for (Row const& row : *rows)
    {
        Result<size_t> const source = read_index(row[0]);
        Result<size_t> const target = read_index(row[1]);
        if (!source || !target || *source >= source_size || *target >= target_size)
            return std::unexpected("landmark index out of range in " + path_text(path) + ": " + row[0] + ' ' + row[1]);
        if (!row[2].empty() && row[2] != "mouth")
            return std::unexpected("unknown landmark label in " + path_text(path) + ": " + row[2]);
        if (used_source[*source] || used_target[*target])
            return std::unexpected("a landmark vertex is listed twice in " + path_text(path));
        used_source[*source] = true;
        used_target[*target] = true;
        pairs.push_back({*source, *target, row[2] == "mouth"});
    }
    return pairs;
}

Result<std::vector<double>> read_weights(fs::path const& path, size_t target_size)
{
    Result<std::vector<Row>> const rows = read_rows(path);
    if (!rows)
        return std::unexpected(rows.error());

    std::vector<double> weights(target_size, 0.0);
    std::vector<bool> used(target_size);
    for (Row const& row : *rows)
    {
        Result<size_t> const index = read_index(row[0]);
        Result<double> const weight = read_number(row[1]);
        if (!index || *index >= target_size || !weight || *weight < 0.0 || *weight > 1.0)
            return std::unexpected("invalid target index or weight in " + path_text(path) + ": " + row[0] + ' ' + row[1]);
        if (used[*index])
            return std::unexpected("weight is listed twice in " + path_text(path) + ": " + row[0]);
        used[*index] = true;
        weights[*index] = *weight;
    }
    return weights;
}

bool has_extension(fs::path const& path, std::string_view extension)
{
    std::string actual = path_text(path.extension());
    std::ranges::transform(actual, actual.begin(), [](char letter)
    {
        return letter >= 'A' && letter <= 'Z' ? static_cast<char>(letter - 'A' + 'a') : letter;
    });
    return actual == extension;
}

Result<Mesh> read_source(fs::path const& path, std::optional<size_t> block)
{
    if (has_extension(path, ".obj"))
    {
        if (block)
            return std::unexpected("shape block selectors apply to NIF input only");
        return read_obj(path);
    }
    if (!has_extension(path, ".nif"))
        return std::unexpected("expected a .nif or triangulated .obj input: " + path_text(path));

    Result<NifMesh> input = read_nif(path, block);
    if (!input)
        return std::unexpected(input.error());
    return std::move(input->mesh);
}

Result<void> inspect(fs::path const& path)
{
    Result<std::vector<ShapeInfo>> const shapes = inspect_nif(path);
    if (!shapes)
        return std::unexpected(shapes.error());

    std::cout << "Block\tVertices\tTriangles\tType\tName\n";
    for (ShapeInfo const& shape : *shapes)
        std::cout << shape.block << '\t' << shape.vertices << '\t' << shape.triangles << '\t' << shape.type << '\t' << shape.name << '\n';
    return {};
}

Result<void> extract(std::span<fs::path const> arguments)
{
    if (arguments.size() < 2 || !has_extension(arguments[1], ".obj"))
        return std::unexpected("extract requires an input NIF and an output OBJ");

    constexpr std::array<std::string_view, 1> allowed{"--shape"};
    Result<Options> const options = read_options(arguments.subspan(2), allowed);
    if (!options)
        return std::unexpected(options.error());
    Result<std::optional<size_t>> const block = shape_option(*options, "--shape");
    if (!block)
        return std::unexpected(block.error());

    Result<NifMesh> const source = read_nif(arguments[0], *block);
    if (!source)
        return std::unexpected(source.error());
    return write_obj(source->mesh, arguments[1]);
}

void report_tri(TriAudit const& tri, bool matched_base)
{
    std::cout << "TRI matches " << tri.vertices << " vertices. Found " << tri.morphs << " morphs. "
        << (tri.compared_faces ? "Triangle indices match.\n" : "No triangulated face layout was compared.\n");
    if (matched_base)
        std::cout << "TRI base positions match the neutral target after aligning origins.\n";
    if (tri.checked_poses != 0)
        std::cout << "Checked " << tri.checked_poses << " individual morph poses at 25%, 50%, 75%, and 100% without new flipped or collapsed triangles.\n";
}

Result<std::optional<TriAudit>> check_base_tri(Options const& options, Mesh const& target,
    std::span<Vertex const> fitted)
{
    Options::const_iterator const file = options.find("--base-tri");
    if (file == options.end())
        return std::optional<TriAudit>{};
    Result<TriAudit> const checked = audit_tri(file->second, target, {fitted, true});
    if (!checked)
        return std::unexpected(checked.error());
    return std::optional<TriAudit>(*checked);
}

Result<void> verify(std::span<fs::path const> arguments)
{
    if (arguments.size() < 2)
        return std::unexpected("verify requires a target NIF and a converted NIF");

    constexpr std::array<std::string_view, 3> tri_options{"--tri", "--base-tri", "--morph-tri"};
    constexpr std::array<std::string_view, 5> allowed{"--shape", "--weights", tri_options[0], tri_options[1], tri_options[2]};
    Result<Options> const options = read_options(arguments.subspan(2), allowed);
    if (!options)
        return std::unexpected(options.error());
    Result<std::optional<size_t>> const block = shape_option(*options, "--shape");
    if (!block)
        return std::unexpected(block.error());

    Result<NifMesh> const target = read_nif(arguments[0], *block);
    if (!target)
        return std::unexpected(target.error());
    Result<NifMesh> const candidate = read_nif(arguments[1], target->block);
    if (!candidate)
        return std::unexpected(candidate.error());
    Result<NifAudit> const result = audit_nif(*target, *candidate);
    if (!result)
        return std::unexpected(result.error());

    size_t protected_count = 0;
    if (options->contains("--weights"))
    {
        Result<std::vector<double>> const weights = read_weights(options->at("--weights"), target->mesh.vertices.size());
        if (!weights)
            return std::unexpected(weights.error());
        for (size_t index = 0; index < weights->size(); ++index)
        {
            if ((*weights)[index] != 0.0)
                continue;
            ++protected_count;
            if (target->mesh.vertices[index] != candidate->mesh.vertices[index])
                return std::unexpected("protected target vertex moved: " + std::to_string(index));
        }
    }

    std::cout << "Target metadata and triangle indices match. Moved " << result->moved_vertices
        << " vertices. Maximum displacement " << result->max_displacement << ". Protected " << protected_count
        << " vertices. Flipped " << result->flipped_triangles << " triangles. Collapsed " << result->collapsed_triangles
        << " triangles.\n";
    if (result->flipped_triangles != 0 || result->collapsed_triangles != 0)
        return std::unexpected("converted NIF adds flipped or collapsed triangles");
    for (std::string_view const option : tri_options)
    {
        Options::const_iterator const file = options->find(option);
        if (file == options->end())
            continue;
        bool const match_base = option == "--base-tri";
        std::span<Vertex const> const fitted = option == "--tri" ? std::span<Vertex const>{} : candidate->mesh.vertices;
        Result<TriAudit> const tri = audit_tri(file->second, target->mesh, {fitted, match_base});
        if (!tri)
            return std::unexpected(tri.error());
        report_tri(*tri, match_base);
    }
    return {};
}

Result<void> convert(std::span<fs::path const> arguments, Conversion command)
{
    bool const copy = command == Conversion::e_copy;
    bool const create_map = command == Conversion::e_map;
    if (arguments.size() < 3 || !has_extension(arguments[1], ".nif") ||
        !has_extension(arguments[2], create_map ? ".sfmap" : ".nif"))
        return std::unexpected("expected a source mesh, a target NIF template, and an output file for this command");
    constexpr std::array<std::string_view, 10> allowed{
        "--source-shape", "--target-shape", "--landmarks", "--weights", "--max-distance", "--lock-boundary",
        "--neutral", "--neutral-shape", "--mapping", "--base-tri"};
    constexpr std::array<std::string_view, 3> copy_options{"--source-shape", "--target-shape", "--base-tri"};
    std::span<std::string_view const> const allowed_options = copy ? std::span<std::string_view const>(copy_options) :
        std::span(allowed).first(create_map ? 6 : allowed.size());
    Result<Options> const options = read_options(arguments.subspan(3), allowed_options);
    if (!options)
        return std::unexpected(options.error());
    bool const use_map = options->contains("--mapping");
    if (use_map && (options->contains("--landmarks") || options->contains("--weights") ||
        options->contains("--max-distance") || options->contains("--lock-boundary")))
        return std::unexpected("--mapping supplies the correspondence and weights; set those options when building the map");

    Result<std::optional<size_t>> const source_block = shape_option(*options, "--source-shape");
    Result<std::optional<size_t>> const target_block = shape_option(*options, "--target-shape");
    if (!source_block || !target_block)
        return std::unexpected(source_block ? target_block.error() : source_block.error());

    Result<Mesh> const source = read_source(arguments[0], *source_block);
    if (!source)
        return std::unexpected(source.error());
    Result<NifMesh> target = read_nif(arguments[1], *target_block);
    if (!target)
        return std::unexpected(target.error());

    if (copy)
    {
        if (!same_vertex_layout(*source, target->mesh))
            return std::unexpected("source and target vertex layouts differ; use fit for different topologies");
        Result<std::optional<TriAudit>> const tri = check_base_tri(*options, target->mesh, source->vertices);
        if (!tri)
            return std::unexpected(tri.error());
        Result<void> const saved = write_nif(*target, source->vertices, arguments[2]);
        if (saved && *tri)
            report_tri(**tri, true);
        return saved;
    }

    std::optional<Mesh> neutral;
    if (options->contains("--neutral"))
    {
        Result<std::optional<size_t>> const block = shape_option(*options, "--neutral-shape");
        if (!block)
            return std::unexpected(block.error());
        Result<Mesh> mesh = read_source(options->at("--neutral"), *block);
        if (!mesh)
            return std::unexpected(mesh.error());
        neutral.emplace(std::move(*mesh));
    }
    else if (options->contains("--neutral-shape"))
        return std::unexpected("--neutral-shape requires --neutral");
    Mesh const& reference = neutral ? *neutral : *source;

    std::vector<Landmark> landmarks;
    if (options->contains("--landmarks"))
    {
        Result<std::vector<Landmark>> pairs = read_landmarks(options->at("--landmarks"), reference.vertices.size(), target->mesh.vertices.size());
        if (!pairs)
            return std::unexpected(pairs.error());
        landmarks = std::move(*pairs);
    }

    std::vector<double> weights;
    if (options->contains("--weights"))
    {
        Result<std::vector<double>> values = read_weights(options->at("--weights"), target->mesh.vertices.size());
        if (!values)
            return std::unexpected(values.error());
        weights = std::move(*values);
    }

    std::optional<double> max_distance;
    if (options->contains("--max-distance"))
    {
        Result<double> const distance = read_number(path_text(options->at("--max-distance")));
        if (!distance || *distance <= 0.0)
            return std::unexpected("--max-distance must be a positive finite number");
        max_distance = *distance;
    }

    FitOptions const settings{options->contains("--lock-boundary"), landmarks, weights, max_distance};
    Result<SurfaceMap> const mapping = use_map ? read_surface_map(options->at("--mapping"), reference, target->mesh) :
        build_surface_map(reference, target->mesh, settings);
    if (!mapping)
        return std::unexpected(mapping.error());
    if (create_map)
        return write_surface_map(*mapping, reference, target->mesh, arguments[2]);

    Result<FitResult> const result = apply_surface_map(*source, target->mesh, neutral ? &*neutral : nullptr, *mapping);
    if (!result)
        return std::unexpected(result.error());

    Result<std::optional<TriAudit>> const head_tri = check_base_tri(*options, target->mesh, result->vertices);
    if (!head_tri)
        return std::unexpected(head_tri.error());

    Result<void> const saved = write_nif(*target, result->vertices, arguments[2]);
    if (saved)
    {
        std::cout << "Fitted " << result->accepted << " vertices. Skipped " << result->skipped
            << " by distance or normal and " << target->mesh.vertices.size() - result->accepted - result->skipped << " by weight.\n";
        if (result->edge_adjusted != 0)
            std::cout << "Limited abrupt displacement changes at " << result->edge_adjusted << " vertices.\n";
        if (result->limited != 0)
            std::cout << "Reduced displacement at " << result->limited << " vertices to prevent folded triangles.\n";
        if (*head_tri)
            report_tri(**head_tri, true);
    }
    return saved;
}

Result<void> run(std::span<fs::path const> arguments)
{
    if (arguments.empty() || arguments.front() == "--help" || arguments.front() == "-h")
    {
        std::cout << Usage;
        return {};
    }

    fs::path const& command = arguments.front();
    if (command == "inspect" && arguments.size() == 2)
        return inspect(arguments[1]);
    if (command == "extract")
        return extract(arguments.subspan(1));
    if (command == "verify")
        return verify(arguments.subspan(1));
    if (command == "fit")
        return convert(arguments.subspan(1), Conversion::e_fit);
    if (command == "copy")
        return convert(arguments.subspan(1), Conversion::e_copy);
    if (command == "map")
        return convert(arguments.subspan(1), Conversion::e_map);
    return std::unexpected("invalid command or arguments; run skyrim-face --help");
}

} // namespace
} // namespace skyrim_face

#ifdef _WIN32
int wmain(int argc, wchar_t** argv)
#else
int main(int argc, char** argv)
#endif
{
    std::vector<std::filesystem::path> arguments(argv + 1, argv + argc);
    skyrim_face::Result<void> const result = skyrim_face::run(arguments);
    if (result)
        return 0;
    std::cerr << "Error: " << result.error() << '\n';
    return 1;
}
