//
// Created by AmazingBuff on 2026/11/27.
//

#include "fit.h"

#include <CGAL/AABB_traits_3.h>
#include <CGAL/AABB_tree.h>
#include <CGAL/AABB_triangle_primitive_3.h>
#include <CGAL/Simple_cartesian.h>
#include <Eigen/Cholesky>
#include <Eigen/Geometry>
#include <Eigen/QR>

#include <algorithm>
#include <functional>
#include <limits>
#include <map>
#include <queue>
#include <ranges>

namespace skyrim_face
{

namespace
{

using Kernel = CGAL::Simple_cartesian<double>;
using Point = Kernel::Point_3;
using Surface = std::vector<Kernel::Triangle_3>;
using Primitive = CGAL::AABB_triangle_primitive_3<Kernel, Surface::const_iterator>;
using SurfaceTree = CGAL::AABB_tree<CGAL::AABB_traits_3<Kernel, Primitive>>;
using LandmarkMatrix = Eigen::Matrix<double, 3, Eigen::Dynamic>;
using SharedPositions = std::map<std::array<double, 3>, std::vector<size_t>>;
using EdgeIncidence = std::map<std::array<size_t, 2>, size_t>;
using NeighborGraph = std::vector<std::vector<std::pair<size_t, double>>>;

constexpr double Default_Distance_Fraction = 0.12;
constexpr double Landmark_Radius_Fraction = 0.18;
constexpr double Maximum_Landmark_Blend = 0.85;
constexpr double Minimum_Normal_Dot = 0.25;
constexpr double Minimum_Area_Fraction = 0.05;
constexpr double Maximum_Edge_Displacement_Ratio = 0.30;
constexpr double Boundary_Transition_Fraction = 0.022;
constexpr int Maximum_Edge_Passes = 128;
constexpr int Maximum_Guided_Edge_Passes = 1024;
constexpr int Guided_Smoothing_Passes = 12;

struct EdgeConstraint
{
    size_t first;
    size_t second;
    double allowance;
    double first_share;
    double second_share;
};

struct WeightedEdge
{
    size_t first;
    size_t second;
    double weight;
};

Point to_point(Vertex const& point)
{
    return {point.x(), point.y(), point.z()};
}

Result<Eigen::Affine3d> align_landmarks(
    Mesh const& source, Mesh const& target, std::span<Landmark const> landmarks)
{
    if (landmarks.empty())
        return Eigen::Affine3d::Identity();
    if (landmarks.size() < 3)
        return std::unexpected("landmark alignment requires at least three pairs");

    Eigen::Index const count = static_cast<Eigen::Index>(landmarks.size());
    LandmarkMatrix from(3, count);
    LandmarkMatrix to(3, count);
    for (Eigen::Index i = 0; i < count; ++i)
    {
        Landmark const& pair = landmarks[static_cast<size_t>(i)];
        from.col(i) = source.vertices[pair.source];
        to.col(i) = target.vertices[pair.target];
    }

    LandmarkMatrix const centered_from = from.colwise() - from.rowwise().mean();
    LandmarkMatrix const centered_to = to.colwise() - to.rowwise().mean();
    if (centered_from.colPivHouseholderQr().rank() < 2 || centered_to.colPivHouseholderQr().rank() < 2)
        return std::unexpected("landmarks must span at least two directions on each mesh");

    Eigen::Matrix4d const transform = Eigen::umeyama(from, to, true);
    if (!transform.allFinite() || transform.topLeftCorner<3, 3>().norm() == 0.0)
        return std::unexpected("could not align landmark positions");
    return Eigen::Affine3d(transform);
}

Vertex face_normal(Triangle const& face, std::span<Vertex const> vertices)
{
    Vertex const& origin = vertices[face[0]];
    return (vertices[face[1]] - origin).cross(vertices[face[2]] - origin);
}

std::vector<Vertex> vertex_normals(Mesh const& mesh)
{
    std::vector<Vertex> normals(mesh.vertices.size(), Vertex::Zero());
    for (Triangle const& face : mesh.triangles)
    {
        Vertex const normal = face_normal(face, mesh.vertices);
        for (size_t index : face)
            normals[index] += normal;
    }
    return normals;
}

Result<size_t> limit_folded_faces(Mesh const& target, SharedPositions const& shared, std::vector<Vertex>& fitted)
{
    std::vector<Vertex> original_normals;
    original_normals.reserve(target.triangles.size());
    for (Triangle const& face : target.triangles)
        original_normals.push_back(face_normal(face, target.vertices));

    std::vector<bool> affected(fitted.size());
    std::vector<bool> adjusted(fitted.size());
    for (int pass = 0; pass <= 12; ++pass)
    {
        std::fill(affected.begin(), affected.end(), false);
        bool passed = true;
        for (size_t index = 0; index < target.triangles.size(); ++index)
        {
            Triangle const& face = target.triangles[index];
            Vertex const& normal = original_normals[index];
            double const area_along_original = face_normal(face, fitted).dot(normal);
            if (area_along_original < Minimum_Area_Fraction * normal.squaredNorm())
            {
                for (size_t vertex : face)
                    affected[vertex] = true;
                passed = false;
            }
        }
        if (passed)
            return static_cast<size_t>(std::count(adjusted.begin(), adjusted.end(), true));
        if (pass == 12)
            break;

        for (std::vector<size_t> const& vertices : shared | std::views::values)
        {
            if (!std::ranges::any_of(vertices, [&affected](size_t vertex) { return affected[vertex]; }))
                continue;

            size_t const first = vertices.front();
            Vertex const& original = target.vertices[first];
            if (fitted[first] == original)
                continue;

            Vertex const reduced = 0.5 * (fitted[first] + original);
            for (size_t vertex : vertices)
            {
                fitted[vertex] = reduced;
                adjusted[vertex] = true;
            }
        }
    }
    return std::unexpected("fitting would fold target faces; reduce the fit weights or refine the landmarks");
}

SharedPositions shared_vertices(Mesh const& mesh)
{
    SharedPositions groups;
    for (size_t index = 0; index < mesh.vertices.size(); ++index)
    {
        Vertex const& point = mesh.vertices[index];
        groups[{point.x(), point.y(), point.z()}].push_back(index);
    }
    return groups;
}

std::vector<size_t> vertex_representatives(SharedPositions const& shared, size_t vertex_count)
{
    std::vector<size_t> representative(vertex_count);
    for (std::vector<size_t> const& group : shared | std::views::values)
        for (size_t vertex : group)
            representative[vertex] = group.front();
    return representative;
}

EdgeIncidence geometric_edges(Mesh const& mesh, SharedPositions const& shared)
{
    std::vector<size_t> const representative = vertex_representatives(shared, mesh.vertices.size());
    EdgeIncidence incidence;
    for (Triangle const& face : mesh.triangles)
    {
        Triangle const corners{representative[face[0]], representative[face[1]], representative[face[2]]};
        if (corners[0] == corners[1] || corners[1] == corners[2] || corners[2] == corners[0])
            continue;

        for (size_t index = 0; index < corners.size(); ++index)
        {
            auto const [first, second] = std::minmax(corners[index], corners[(index + 1) % corners.size()]);
            ++incidence[{first, second}];
        }
    }
    return incidence;
}

std::vector<bool> boundary_vertices(Mesh const& mesh, SharedPositions const& shared)
{
    std::vector<bool> boundary(mesh.vertices.size());
    for (auto const& [edge, count] : geometric_edges(mesh, shared))
    {
        if (count == 1)
        {
            boundary[edge[0]] = true;
            boundary[edge[1]] = true;
        }
    }
    return boundary;
}

NeighborGraph weighted_mesh_neighbors(Mesh const& mesh, EdgeIncidence const& edges)
{
    NeighborGraph neighbors(mesh.vertices.size());
    for (auto const& [edge, count] : edges)
    {
        auto const [first, second] = edge;
        double const length = (mesh.vertices[first] - mesh.vertices[second]).norm();
        neighbors[first].emplace_back(second, length);
        neighbors[second].emplace_back(first, length);
    }
    return neighbors;
}

std::vector<double> distances_from(NeighborGraph const& neighbors, std::span<size_t const> starts, double radius)
{
    using Step = std::pair<double, size_t>;
    std::priority_queue<Step, std::vector<Step>, std::greater<>> pending;
    std::vector<double> distance(neighbors.size(), radius);
    for (size_t index : starts)
    {
        if (distance[index] == 0.0)
            continue;
        distance[index] = 0.0;
        pending.emplace(0.0, index);
    }
    while (!pending.empty())
    {
        auto const [length, vertex] = pending.top();
        pending.pop();
        if (length != distance[vertex])
            continue;
        for (auto const& [neighbor, edge_length] : neighbors[vertex])
        {
            double const next = length + edge_length;
            if (next < distance[neighbor])
            {
                distance[neighbor] = next;
                pending.emplace(next, neighbor);
            }
        }
    }
    return distance;
}

double group_weight(std::vector<size_t> const& group, std::span<double const> weights)
{
    double result = 1.0;
    if (!weights.empty())
        for (size_t index : group)
            result = std::min(result, weights[index]);
    return result;
}

struct BoundaryFalloff
{
    Vertex axis;
    double end;
    double width;
};

struct BoundaryFit
{
    Vertex center;
    Vertex aligned_center;
    Vertex extents;
    Eigen::Matrix3d transform;
    std::vector<BoundaryFalloff> falloffs;
};

std::optional<BoundaryFit> fit_mobile_boundary(Mesh const& target, std::vector<Vertex> const& aligned,
    FitOptions const& options, SharedPositions const& shared, std::vector<bool> const& boundary,
    double diagonal, double maximum_distance_squared)
{
    if (options.lock_boundary || options.weights.empty() || options.landmarks.size() < 4)
        return std::nullopt;

    std::vector<Vertex> mobile;
    Eigen::AlignedBox3d opening_bounds;
    for (std::vector<size_t> const& group : shared | std::views::values)
    {
        if (boundary[group.front()] && group_weight(group, options.weights) > 0.0)
        {
            Vertex const& position = target.vertices[group.front()];
            mobile.push_back(position);
            opening_bounds.extend(position);
        }
    }
    // A single local fit is suitable when the explicitly movable opening has a compact extent.
    if (mobile.empty() || opening_bounds.sizes().maxCoeff() > 0.22 * diagonal)
        return std::nullopt;

    double const reach = 0.05 * diagonal;
    bool const tagged = std::ranges::any_of(options.landmarks, &Landmark::mouth);
    std::vector<std::pair<double, size_t>> nearby;
    for (size_t index = 0; index < options.landmarks.size(); ++index)
    {
        Landmark const& pair = options.landmarks[index];
        if (tagged && !pair.mouth)
            continue;
        Vertex const& position = target.vertices[pair.target];
        if ((aligned[pair.source] - position).squaredNorm() > maximum_distance_squared)
            continue;
        double best = std::numeric_limits<double>::infinity();
        for (Vertex const& vertex : mobile)
            best = std::min(best, (position - vertex).squaredNorm());
        if (best <= reach * reach)
            nearby.emplace_back(best, index);
    }
    if (nearby.size() < 4)
        return std::nullopt;

    if (!tagged)
    {
        std::ranges::sort(nearby);
        nearby.resize(4);
    }
    BoundaryFit fit{Vertex::Zero(), Vertex::Zero(), Vertex::Zero(), Eigen::Matrix3d::Identity(), {}};
    Eigen::AlignedBox3d landmarks;
    for (auto const& [distance, index] : nearby)
    {
        Landmark const& pair = options.landmarks[index];
        fit.center += target.vertices[pair.target];
        fit.aligned_center += aligned[pair.source];
        landmarks.extend(target.vertices[pair.target]);
    }
    fit.center /= static_cast<double>(nearby.size());
    fit.aligned_center /= static_cast<double>(nearby.size());
    fit.extents = 0.5 * landmarks.sizes() + Vertex::Constant(0.043 * diagonal);

    Eigen::Matrix3d covariance = Eigen::Matrix3d::Zero();
    Eigen::Matrix3d cross_covariance = Eigen::Matrix3d::Zero();
    for (auto const& [distance, index] : nearby)
    {
        Landmark const& pair = options.landmarks[index];
        Vertex const position = target.vertices[pair.target] - fit.center;
        covariance += position * position.transpose();
        cross_covariance += position * (aligned[pair.source] - fit.aligned_center).transpose();
    }
    double const prior = 0.04 * covariance.trace();
    if (prior == 0.0)
        return std::nullopt;
    covariance.diagonal().array() += prior;
    cross_covariance.diagonal().array() += prior;
    fit.transform = covariance.ldlt().solve(cross_covariance).transpose();
    if (!fit.transform.allFinite() || fit.transform.determinant() <= 0.0)
        return std::nullopt;
    for (size_t index = 0; index < options.landmarks.size(); ++index)
    {
        if (std::ranges::any_of(nearby, [index](auto const& point) { return point.second == index; }))
            continue;

        Vertex const direction = target.vertices[options.landmarks[index].target] - fit.center;
        if (direction.squaredNorm() == 0.0)
            continue;
        Vertex const axis = direction / direction.squaredNorm();
        double start = 0.52;
        if (tagged)
        {
            for (auto const& [distance, included] : nearby)
            {
                Vertex const point = target.vertices[options.landmarks[included].target] - fit.center;
                start = std::max(start, point.dot(axis) + 0.025);
            }
            start = std::min(start, 0.92);
        }
        // Keep the fitted opening's landmarks in the plateau while fading before a separate feature.
        double const end = std::max(0.84, (start + 0.98) * 0.5);
        fit.falloffs.push_back({axis, end, end - start});
    }
    return fit;
}

double smooth_step(double value)
{
    double const t = std::clamp(value, 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
}

void taper_boundary_near_fixed(Mesh const& target, SharedPositions const& shared, double radius, SurfaceMap& mapping)
{
    std::vector<size_t> fixed;
    for (std::vector<size_t> const& group : shared | std::views::values)
    {
        size_t const index = group.front();
        if (mapping.samples[index].influence == 0.0)
            fixed.push_back(index);
    }
    if (fixed.empty())
        return;

    NeighborGraph const neighbors = weighted_mesh_neighbors(target, geometric_edges(target, shared));
    std::vector<double> const distance = distances_from(neighbors, fixed, radius);
    for (std::vector<size_t> const& group : shared | std::views::values)
    {
        double const taper = smooth_step(distance[group.front()] / radius);
        for (size_t index : group)
            mapping.samples[index].boundary_blend *= taper;
    }
}

void add_boundary_fit(SurfaceSample& sample, BoundaryFit const& fit, Vertex const& position,
    double maximum_distance_squared)
{
    Vertex const from_center = position - fit.center;
    double const radius = from_center.cwiseQuotient(fit.extents).norm();
    double blend = smooth_step((1.55 - radius) / 0.55);
    if (blend == 0.0)
        return;
    for (BoundaryFalloff const& falloff : fit.falloffs)
        blend = std::min(blend, smooth_step((falloff.end - from_center.dot(falloff.axis)) / falloff.width));
    Vertex const displacement = fit.transform * from_center + fit.aligned_center - position;
    if (displacement.squaredNorm() <= maximum_distance_squared)
    {
        sample.boundary_blend = blend;
        sample.boundary_offset = displacement;
    }
}

struct LandmarkGuide
{
    std::vector<Vertex> offsets;
    std::vector<double> coverage;
    std::map<size_t, SurfaceSample> matches;
};

Result<LandmarkGuide> guide_landmarks(Mesh const& reference, std::vector<Vertex> const& aligned,
    std::vector<size_t> const& surface_indices, Mesh const& target, SharedPositions const& shared,
    std::span<Landmark const> landmarks, double radius, double max_distance_squared)
{
    LandmarkGuide guide;
    if (landmarks.empty())
        return guide;

    size_t const vertex_count = target.vertices.size();
    std::vector<size_t> const representatives = vertex_representatives(shared, vertex_count);
    NeighborGraph const neighbors = weighted_mesh_neighbors(target, geometric_edges(target, shared));

    guide.offsets.resize(vertex_count, Vertex::Zero());
    guide.coverage.resize(vertex_count);
    std::vector<double> influence(vertex_count, 1.0);
    std::vector<double> distance(vertex_count);
    std::map<size_t, size_t> source_by_target;
    for (Landmark const& pair : landmarks)
    {
        size_t const point = representatives[pair.target];
        auto const [existing, inserted] = source_by_target.emplace(point, pair.source);
        if (!inserted)
        {
            if (aligned[pair.source] != aligned[existing->second])
                return std::unexpected("coincident target landmarks must pair with the same source position");
            continue;
        }

        Vertex const offset = aligned[pair.source] - target.vertices[point];
        if (offset.squaredNorm() > max_distance_squared)
            continue;

        for (size_t face : surface_indices)
        {
            Triangle const& triangle = reference.triangles[face];
            auto const corner = std::ranges::find(triangle, pair.source);
            if (corner == triangle.end())
                continue;
            guide.matches.emplace(point, SurfaceSample{face, 1.0, Vertex::Unit(corner - triangle.begin()), 1.0, Vertex::Zero()});
            break;
        }

        using Step = std::pair<double, size_t>;
        std::priority_queue<Step, std::vector<Step>, std::greater<>> pending;
        std::fill(distance.begin(), distance.end(), std::numeric_limits<double>::infinity());
        distance[point] = 0.0;
        pending.emplace(0.0, point);
        while (!pending.empty())
        {
            auto const [length, vertex] = pending.top();
            pending.pop();
            if (length != distance[vertex])
                continue;

            double const fraction = length / radius;
            double const taper = 1.0 - fraction;
            double const weight = taper * taper / (fraction * fraction + 0.001);
            guide.offsets[vertex] += weight * offset;
            influence[vertex] += weight;
            for (auto const& [neighbor, edge_length] : neighbors[vertex])
            {
                double const next = length + edge_length;
                if (next < radius && next < distance[neighbor])
                {
                    distance[neighbor] = next;
                    pending.emplace(next, neighbor);
                }
            }
        }
    }

    for (size_t index = 0; index < vertex_count; ++index)
    {
        guide.offsets[index] /= influence[index];
        guide.coverage[index] = 1.0 - 1.0 / influence[index];
    }
    return guide;
}

bool can_deform(SurfaceSample const& sample, bool relative)
{
    return sample.influence > 0.0 && (!relative || sample.projection_fraction > 0.0);
}

bool smooth_offset_field(std::span<WeightedEdge const> neighbors, std::span<double const> blend,
    int passes, std::vector<Vertex>& offsets)
{
    if (neighbors.empty())
        return false;
    std::vector<double> neighbor_weight(offsets.size(), 1.0);
    for (WeightedEdge const& edge : neighbors)
    {
        neighbor_weight[edge.first] += edge.weight;
        neighbor_weight[edge.second] += edge.weight;
    }

    std::vector<Vertex> const observed = offsets;
    std::vector<Vertex> next;
    for (int pass = 0; pass < passes; ++pass)
    {
        next = observed;
        for (WeightedEdge const& edge : neighbors)
        {
            next[edge.first] += edge.weight * offsets[edge.second];
            next[edge.second] += edge.weight * offsets[edge.first];
        }
        for (size_t vertex = 0; vertex < offsets.size(); ++vertex)
        {
            if (blend[vertex] > 0.0)
                offsets[vertex] = (1.0 - blend[vertex]) * observed[vertex] +
                    blend[vertex] * (next[vertex] / neighbor_weight[vertex]);
        }
    }
    return offsets != observed;
}

bool smooth_guided_displacements(Mesh const& target, SurfaceMap const& mapping,
    std::vector<EdgeConstraint> const& edges, std::vector<Vertex>& offsets)
{
    Eigen::AlignedBox3d bounds;
    for (Vertex const& position : target.vertices)
        bounds.extend(position);
    double const smoothing_length = 0.025 * bounds.diagonal().norm();
    std::vector<WeightedEdge> neighbors;
    for (EdgeConstraint const& edge : edges)
    {
        if (edge.first_share == 0.0 || edge.second_share == 0.0)
            continue;
        double const length = edge.allowance / Maximum_Edge_Displacement_Ratio;
        double const ratio = smoothing_length / length;
        neighbors.push_back({edge.first, edge.second, std::min(4.0, ratio * ratio)});
    }
    std::vector<double> blend;
    blend.reserve(offsets.size());
    for (SurfaceSample const& sample : mapping.samples)
        blend.push_back(sample.projection_fraction < 1.0 ? 1.0 : 0.0);
    return smooth_offset_field(neighbors, blend, Guided_Smoothing_Passes, offsets);
}

void smooth_boundary_transition(Mesh const& target, SharedPositions const& shared, SurfaceMap const& mapping,
    std::vector<Vertex>& fitted)
{
    if (std::ranges::none_of(mapping.samples, [](SurfaceSample const& sample) { return sample.boundary_blend > 0.0; }))
        return;

    Eigen::AlignedBox3d bounds;
    std::vector<Vertex> offsets;
    offsets.reserve(fitted.size());
    for (size_t index = 0; index < fitted.size(); ++index)
    {
        bounds.extend(target.vertices[index]);
        offsets.push_back(fitted[index] - target.vertices[index]);
    }
    double const diagonal = bounds.diagonal().norm();
    double const transition_reach = 0.03 * diagonal;
    double const fixed_collar = 0.009 * diagonal;
    double const collar_fade = 0.007 * diagonal;
    EdgeIncidence const edges = geometric_edges(target, shared);
    std::vector<WeightedEdge> neighbors;
    std::vector<size_t> steep;
    std::vector<size_t> opening;
    for (auto const& [edge, count] : edges)
    {
        auto const [first, second] = edge;
        SurfaceSample const& a = mapping.samples[first];
        SurfaceSample const& b = mapping.samples[second];
        double const length = (target.vertices[first] - target.vertices[second]).norm();
        if (count == 1)
        {
            opening.push_back(first);
            opening.push_back(second);
        }
        if (std::abs(a.boundary_blend - b.boundary_blend) > 1e-6 &&
            (offsets[first] - offsets[second]).norm() > 0.25 * length)
        {
            steep.push_back(first);
            steep.push_back(second);
        }
        if (a.influence > 0.0 && b.influence > 0.0)
        {
            double const ratio = 0.028 * diagonal / length;
            neighbors.push_back({first, second, std::min(6.0, ratio * ratio)});
        }
    }
    if (steep.empty())
        return;

    NeighborGraph const graph = weighted_mesh_neighbors(target, edges);
    std::vector<double> const distance = distances_from(graph, steep, transition_reach);
    std::vector<double> const gap = distances_from(graph, opening, fixed_collar + collar_fade);
    std::vector<double> blend(offsets.size(), 0.0);
    for (std::vector<size_t> const& group : shared | std::views::values)
    {
        size_t const index = group.front();
        SurfaceSample const& sample = mapping.samples[index];
        if (sample.influence > 0.0 && sample.projection_fraction < 1.0)
            blend[index] = smooth_step(1.0 - distance[index] / transition_reach) *
                smooth_step((gap[index] - fixed_collar) / collar_fade);
    }
    if (!smooth_offset_field(neighbors, blend, 2 * Guided_Smoothing_Passes, offsets))
        return;

    std::vector<Vertex> candidate = fitted;
    for (std::vector<size_t> const& group : shared | std::views::values)
    {
        size_t const first = group.front();
        if (blend[first] == 0.0)
            continue;
        Vertex const settled = target.vertices[first] + offsets[first];
        for (size_t index : group)
            candidate[index] = settled;
    }
    for (Triangle const& triangle : target.triangles)
    {
        Vertex const normal = face_normal(triangle, target.vertices);
        if (face_normal(triangle, candidate).dot(normal) < Minimum_Area_Fraction * normal.squaredNorm())
            return;
    }
    fitted.swap(candidate);
}

size_t limit_edge_displacements(Mesh const& target, SharedPositions const& shared, SurfaceMap const& mapping,
    bool relative, std::vector<Vertex>& fitted)
{
    std::vector<EdgeConstraint> constraints;
    for (std::array<size_t, 2> const& edge : geometric_edges(target, shared) | std::views::keys)
    {
        auto const [first, second] = edge;
        bool const first_moves = can_deform(mapping.samples[first], relative);
        bool const second_moves = can_deform(mapping.samples[second], relative);
        if (!first_moves && !second_moves)
            continue;

        double const length = (target.vertices[first] - target.vertices[second]).norm();
        double const share = first_moves && second_moves ? 0.5 : 1.0;
        constraints.push_back({first, second, Maximum_Edge_Displacement_Ratio * length,
            first_moves ? share : 0.0, second_moves ? share : 0.0});
    }

    std::vector<Vertex> offsets;
    offsets.reserve(fitted.size());
    for (size_t index = 0; index < fitted.size(); ++index)
        offsets.push_back(fitted[index] - target.vertices[index]);

    bool const guided = !relative && std::ranges::any_of(mapping.samples, [](SurfaceSample const& sample)
    {
        return sample.influence > 0.0 && sample.projection_fraction < 1.0;
    });
    bool adjusted = guided && smooth_guided_displacements(target, mapping, constraints, offsets);
    int const pass_limit = guided ? Maximum_Guided_Edge_Passes : Maximum_Edge_Passes;
    for (int pass = 0; pass < pass_limit; ++pass)
    {
        bool pass_adjusted = false;
        for (EdgeConstraint const& edge : constraints)
        {
            Vertex const delta = offsets[edge.first] - offsets[edge.second];
            double const variation = delta.norm();
            if (variation <= edge.allowance * (1.0 + 1e-6))
                continue;

            Vertex const correction = (1.0 - edge.allowance / variation) * delta;
            offsets[edge.first] -= edge.first_share * correction;
            offsets[edge.second] += edge.second_share * correction;
            pass_adjusted = true;
        }
        if (!pass_adjusted)
            break;
        adjusted = true;
    }
    if (!adjusted)
        return 0;

    double scale = 1.0;
    for (EdgeConstraint const& edge : constraints)
    {
        double const variation = (offsets[edge.first] - offsets[edge.second]).norm();
        if (variation > edge.allowance)
            scale = std::min(scale, edge.allowance / variation);
    }

    size_t count = 0;
    for (std::vector<size_t> const& group : shared | std::views::values)
    {
        size_t const first = group.front();
        if (!can_deform(mapping.samples[first], relative))
            continue;
        Vertex const settled = target.vertices[first] + scale * offsets[first];
        if (settled == fitted[first])
            continue;
        for (size_t index : group)
            fitted[index] = settled;
        count += group.size();
    }
    return count;
}

Vertex barycentric_at(Kernel::Triangle_3 const& triangle, Vertex const& point)
{
    Kernel::Point_3 const& origin = triangle.vertex(0);
    Kernel::Point_3 const& second = triangle.vertex(1);
    Kernel::Point_3 const& third = triangle.vertex(2);
    Vertex const a(origin.x(), origin.y(), origin.z());
    Vertex const ab = Vertex(second.x(), second.y(), second.z()) - a;
    Vertex const ac = Vertex(third.x(), third.y(), third.z()) - a;
    Vertex const normal = ab.cross(ac);
    Vertex const offset = point - a;
    double const weight_b = offset.cross(ac).dot(normal) / normal.squaredNorm();
    double const weight_c = ab.cross(offset).dot(normal) / normal.squaredNorm();
    Vertex const weights = Vertex(1.0 - weight_b - weight_c, weight_b, weight_c).cwiseMax(0.0);
    return weights / weights.sum();
}

} // namespace

Result<SurfaceMap> build_surface_map(Mesh const& reference, Mesh const& target, FitOptions const& options)
{
    Result<Eigen::Affine3d> const alignment = align_landmarks(reference, target, options.landmarks);
    if (!alignment)
        return std::unexpected(alignment.error());

    Surface surface;
    std::vector<size_t> surface_indices;
    std::vector<Vertex> aligned;
    aligned.reserve(reference.vertices.size());
    for (Vertex const& position : reference.vertices)
        aligned.push_back(*alignment * position);
    surface.reserve(reference.triangles.size());
    surface_indices.reserve(reference.triangles.size());
    for (size_t face_index = 0; face_index < reference.triangles.size(); ++face_index)
    {
        Triangle const& face = reference.triangles[face_index];
        Kernel::Triangle_3 const triangle(
            to_point(aligned[face[0]]), to_point(aligned[face[1]]), to_point(aligned[face[2]]));
        if (!triangle.is_degenerate())
        {
            surface.push_back(triangle);
            surface_indices.push_back(face_index);
        }
    }
    if (surface.empty())
        return std::unexpected("the source has no usable triangles");

    SurfaceTree tree(surface.cbegin(), surface.cend());
    tree.accelerate_distance_queries();

    Eigen::AlignedBox3d bounds;
    for (Vertex const& point : target.vertices)
        bounds.extend(point);
    double const diagonal = bounds.diagonal().norm();
    double const max_distance = options.max_distance.value_or(Default_Distance_Fraction * diagonal);
    double const max_distance_squared = max_distance * max_distance;
    std::vector<Vertex> const normals = vertex_normals(target);
    SurfaceMap mapping{*alignment, std::vector<SurfaceSample>(target.vertices.size(), {0, 0.0, Vertex::Zero(), 1.0, Vertex::Zero()}), 0};
    size_t accepted = 0;

    SharedPositions const shared_positions = shared_vertices(target);
    Result<LandmarkGuide> const guide = guide_landmarks(reference, aligned, surface_indices, target, shared_positions,
        options.landmarks, Landmark_Radius_Fraction * diagonal, max_distance_squared);
    if (!guide)
        return std::unexpected(guide.error());
    std::vector<bool> const boundary = options.lock_boundary || !options.weights.empty() ?
        boundary_vertices(target, shared_positions) : std::vector<bool>{};
    std::optional<BoundaryFit> const boundary_fit = fit_mobile_boundary(target, aligned, options, shared_positions, boundary,
        diagonal, max_distance_squared);
    for (std::vector<size_t> const& indices : shared_positions | std::views::values)
    {
        if (options.lock_boundary && boundary[indices.front()])
            continue;

        double const weight = group_weight(indices, options.weights);
        if (weight == 0.0)
            continue;

        size_t const first = indices.front();
        std::map<size_t, SurfaceSample>::const_iterator const anchor = guide->matches.find(first);
        SurfaceSample sample;
        if (anchor != guide->matches.end())
        {
            sample = anchor->second;
            sample.influence = weight;
        }
        else
        {
            Vertex target_normal = Vertex::Zero();
            for (size_t index : indices)
                target_normal += normals[index];
            Vertex const& point = target.vertices[first];
            Vertex landmark_offset = Vertex::Zero();
            double projection_fraction = 1.0;
            if (!guide->offsets.empty())
            {
                landmark_offset = guide->offsets[first];
                projection_fraction -= Maximum_Landmark_Blend * guide->coverage[first];
            }
            Vertex const query = point + landmark_offset;
            auto const [hit, primitive] = tree.closest_point_and_primitive(to_point(query));
            Vertex const closest(hit.x(), hit.y(), hit.z());
            Kernel::Vector_3 const triangle_normal = primitive->supporting_plane().orthogonal_vector();
            Vertex const hit_normal(triangle_normal.x(), triangle_normal.y(), triangle_normal.z());
            if ((closest - point).squaredNorm() > max_distance_squared ||
                target_normal.normalized().dot(hit_normal.normalized()) < Minimum_Normal_Dot)
            {
                // A valid landmark field can carry the absolute fit across a region with no usable scan surface.
                if (landmark_offset.norm() <= 1e-9 * diagonal)
                {
                    mapping.skipped += indices.size();
                    continue;
                }
                sample = {0, weight, Vertex::Zero(), 0.0, landmark_offset};
            }
            else
            {
                size_t const source_triangle = surface_indices[static_cast<size_t>(primitive - surface.cbegin())];
                sample = {source_triangle, weight, barycentric_at(*primitive, closest), projection_fraction, landmark_offset};
            }
        }
        if (boundary_fit)
            add_boundary_fit(sample, *boundary_fit, target.vertices[first], max_distance_squared);

        for (size_t index : indices)
            mapping.samples[index] = sample;
        accepted += indices.size();
    }
    if (accepted == 0)
        return std::unexpected("no vertices matched the source; check alignment, winding, and target weights");
    if (boundary_fit)
        taper_boundary_near_fixed(target, shared_positions, Boundary_Transition_Fraction * diagonal, mapping);
    return mapping;
}

Result<FitResult> apply_surface_map(Mesh const& source, Mesh const& target, Mesh const* source_neutral, SurfaceMap const& mapping)
{
    if (source_neutral && !same_vertex_layout(source, *source_neutral))
        return std::unexpected("the sculpt and its neutral mesh must share the same vertex layout");
    Mesh const& reference = source_neutral ? *source_neutral : source;
    bool const relative = source_neutral != nullptr;
    SharedPositions const shared_positions = shared_vertices(target);
    FitResult result{target.vertices, 0, mapping.skipped, 0, 0};
    for (std::vector<size_t> const& indices : shared_positions | std::views::values)
    {
        size_t const first = indices.front();
        SurfaceSample const& sample = mapping.samples[first];
        if (sample.influence == 0.0)
            continue;
        if (!can_deform(sample, relative))
        {
            result.skipped += indices.size();
            continue;
        }

        Vertex offset = sample.landmark_offset;
        if (sample.projection_fraction > 0.0)
        {
            Triangle const& triangle = reference.triangles[sample.triangle];
            Vertex from = Vertex::Zero();
            for (size_t corner = 0; corner < triangle.size(); ++corner)
            {
                size_t const index = triangle[corner];
                Vertex value = source.vertices[index];
                if (source_neutral)
                    value -= source_neutral->vertices[index];
                from += sample.barycentric[static_cast<Eigen::Index>(corner)] * value;
            }
            if (relative)
                offset = mapping.alignment.linear() * from;
            else
                offset += sample.projection_fraction * (mapping.alignment * from - target.vertices[first] - offset);
        }
        Vertex const fitted = target.vertices[first] + sample.influence * offset;
        for (size_t index : indices)
            result.vertices[index] = fitted;
        result.accepted += indices.size();
    }
    if (result.accepted == 0)
        return std::unexpected("no usable source surface matches for this transfer");

    result.edge_adjusted = limit_edge_displacements(target, shared_positions, mapping, relative, result.vertices);
    if (!relative)
    {
        for (size_t index = 0; index < result.vertices.size(); ++index)
        {
            SurfaceSample const& sample = mapping.samples[index];
            if (sample.boundary_blend == 0.0 || sample.influence == 0.0)
                continue;
            Vertex const boundary_position = target.vertices[index] + sample.influence * sample.boundary_offset;
            result.vertices[index] += sample.boundary_blend * (boundary_position - result.vertices[index]);
        }
    }
    Result<size_t> const limited = limit_folded_faces(target, shared_positions, result.vertices);
    if (!limited)
        return std::unexpected(limited.error());
    result.limited = *limited;
    if (!relative)
        smooth_boundary_transition(target, shared_positions, mapping, result.vertices);
    return result;
}

} // namespace skyrim_face
