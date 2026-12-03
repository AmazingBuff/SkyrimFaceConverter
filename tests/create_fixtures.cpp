//
// Created by AmazingBuff on 2026/11/27.
//

#include <NifFile.hpp>

#include <array>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

namespace
{

bool save_fixture(std::filesystem::path const& path, int cells, int variant, bool sculpted, bool altered_material)
{
    float const scale = 2.0f + static_cast<float>(variant);
    float const x0 = 10.0f * static_cast<float>(variant);
    float const y0 = -3.0f * static_cast<float>(variant);
    float const z0 = 15.0f * static_cast<float>(variant);

    std::vector<nifly::Vector3> vertices;
    std::vector<nifly::Triangle> triangles;
    std::vector<nifly::Vector2> uv;
    for (int row = 0; row <= cells; ++row)
    {
        for (int column = 0; column <= cells; ++column)
        {
            float const u = static_cast<float>(column) / static_cast<float>(cells);
            float const v = static_cast<float>(row) / static_cast<float>(cells);
            float const offset = sculpted ? scale * (0.15f + 0.10f * u - 0.05f * v) : 0.0f;
            vertices.emplace_back(x0 + scale * u, y0 + scale * v, z0 + offset);
            uv.emplace_back(u, v);
        }
    }
    for (int row = 0; row < cells; ++row)
    {
        for (int column = 0; column < cells; ++column)
        {
            uint16_t const a = static_cast<uint16_t>(row * (cells + 1) + column);
            uint16_t const b = static_cast<uint16_t>(a + 1);
            uint16_t const c = static_cast<uint16_t>(a + cells + 1);
            uint16_t const d = static_cast<uint16_t>(c + 1);
            triangles.emplace_back(a, b, d);
            triangles.emplace_back(a, d, c);
        }
    }

    nifly::NifFile file;
    file.Create(nifly::NiVersion::getSSE());
    nifly::NiShape* const head = file.CreateShapeFromData("FixtureHead", &vertices, &triangles, &uv);
    if (!head)
        return false;
    std::string texture = altered_material ? "textures\\fixture\\different.dds" : "textures\\fixture\\head.dds";
    file.SetTextureSlot(head, texture);

    std::vector<nifly::Vector3> const accessory{{x0, y0, z0 + 2.0f}, {x0 + 1.0f, y0, z0 + 2.0f}, {x0, y0 + 1.0f, z0 + 2.0f}};
    std::vector<nifly::Triangle> const accessory_triangle{{0, 1, 2}};
    std::vector<nifly::Vector2> const accessory_uv{{0.0f, 0.0f}, {1.0f, 0.0f}, {0.0f, 1.0f}};
    if (!file.CreateShapeFromData("FixtureAccessory", &accessory, &accessory_triangle, &accessory_uv))
        return false;
    return file.Save(path, {.optimize = false, .sortBlocks = false}) == 0;
}

int make_fixtures(std::filesystem::path const& directory)
{
    constexpr std::array<int, 3> cells{2, 3, 5};
    for (size_t index = 0; index < cells.size(); ++index)
    {
        std::string const label = std::to_string(index);
        int const variant = static_cast<int>(index);
        if (!save_fixture(directory / ("neutral_" + label + ".nif"), cells[index], variant, false, false) ||
            !save_fixture(directory / ("sculpt_" + label + ".nif"), cells[index], variant, true, false))
        {
            std::cerr << "Could not save generated NIF fixtures\n";
            return 1;
        }
    }
    return save_fixture(directory / "altered_material.nif", cells[0], 0, false, true) ? 0 : 1;
}

} // namespace

#ifdef _WIN32
int wmain(int argc, wchar_t** argv)
#else
int main(int argc, char** argv)
#endif
{
    return argc == 2 ? make_fixtures(argv[1]) : 1;
}
