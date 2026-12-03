//
// Created by AmazingBuff on 2026/11/27.
//

#pragma once

#include "mesh.h"

#include <Eigen/Geometry>

#include <optional>
#include <span>

namespace skyrim_face
{

struct Landmark
{
    size_t source;
    size_t target;
    bool mouth = false;
};

struct FitOptions
{
    bool lock_boundary;
    std::span<Landmark const> landmarks;
    std::span<double const> weights;
    std::optional<double> max_distance;
};

struct FitResult
{
    std::vector<Vertex> vertices;
    size_t accepted;
    size_t skipped;
    size_t edge_adjusted;
    size_t limited;
};

struct SurfaceSample
{
    size_t triangle;
    double influence;
    Vertex barycentric;
    double projection_fraction;
    Vertex landmark_offset;
    double boundary_blend = 0.0;
    Vertex boundary_offset = Vertex::Zero();
};

struct SurfaceMap
{
    Eigen::Affine3d alignment;
    std::vector<SurfaceSample> samples;
    size_t skipped;
};

[[nodiscard]] Result<SurfaceMap> build_surface_map(Mesh const& reference, Mesh const& target, FitOptions const& options);
[[nodiscard]] Result<FitResult> apply_surface_map(
    Mesh const& source, Mesh const& target, Mesh const* source_neutral, SurfaceMap const& mapping);

} // namespace skyrim_face
