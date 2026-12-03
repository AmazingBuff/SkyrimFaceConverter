"""Fit the eyelid margins and both lips on their own surface correspondences."""

from __future__ import annotations

from dataclasses import dataclass
from pathlib import Path
import struct

import numpy as np
from scipy.sparse import coo_matrix, diags, eye
from scipy.sparse.linalg import spsolve

from head_geometry import (
    Indices, Mesh, Points, Surface, length, same_indexed_topology, smooth_step, spatial_laplacian,
    vertex_normals, weld,
)


@dataclass(frozen=True)
class FeatureGuide:
    # X, upper-margin Y and Z, lower-margin Y and Z in the shared frame.
    eyelids: Points
    lip_half_width: float
    uv_group: str | None

    @classmethod
    def from_profile(cls, entry: dict) -> FeatureGuide:
        eyelids = np.asarray(entry["eyelids"], dtype=float)
        half_width = float(entry["lip_half_width"])
        uv_group = entry.get("uv_group")
        if (eyelids.ndim != 2 or eyelids.shape[1] != 5 or len(eyelids) < 3
                or not np.isfinite(eyelids).all() or (np.diff(eyelids[:, 0]) <= 0).any()
                or (eyelids[:, 2] <= eyelids[:, 4]).any()
                or not np.isfinite(half_width) or half_width <= 0
                or (uv_group is not None and not isinstance(uv_group, str))):
            raise ValueError("invalid eyelid sections or lip width in the feature profile")
        return cls(eyelids, half_width, uv_group)


@dataclass(frozen=True)
class Cut:
    points: Points
    edges: Indices
    ratios: Points

    def sample(self, mesh: Mesh, parameters: Points, queries: Points) -> Points:
        a, b = mesh.vertices[self.edges].transpose(1, 0, 2)
        deformed = a + self.ratios[:, None] * (b - a)
        return np.column_stack([np.interp(queries, parameters, axis) for axis in deformed.T])

    def parameters(self) -> Points:
        distance = np.r_[0.0, np.cumsum(length(np.diff(self.points, axis=0)))]
        if distance[-1] <= 1e-8:
            raise ValueError("an eyelid or lip section is degenerate")
        return distance / distance[-1]


def sections(mesh: Mesh, x: float, top: float, bottom: float, *, mouth: bool) -> list[Cut]:
    """Trace the front of a sagittal cut along mesh edges, including folded surfaces."""
    sign = mesh.vertices[mesh.triangles, 0] < x
    has_cut = np.any(sign, axis=1) & np.any(~sign, axis=1)
    sign = sign[has_cut]
    pairs = np.sort(mesh.triangles[has_cut][:, [[0, 1], [1, 2], [2, 0]]], axis=2)
    edges = pairs[sign != sign[:, [1, 2, 0]]]
    a, b = mesh.vertices[edges].transpose(1, 0, 2)
    ratios = (x - a[:, 0]) / (b[:, 0] - a[:, 0])
    positions = a + ratios[:, None] * (b - a)
    # Seams can use separate indices for coincident points.
    _, first, inverse = np.unique(positions.round(5), axis=0, return_index=True, return_inverse=True)
    points = positions[first]
    links = np.unique(np.sort(inverse.reshape(-1, 2), axis=1), axis=0)
    neighbors: list[list[int]] = [[] for _ in points]
    for i, j in links[links[:, 0] != links[:, 1]]:
        neighbors[i].append(j)
        neighbors[j].append(i)
    usable = np.flatnonzero((points[:, 1] > 6.0) & (np.minimum(abs(points[:, 2] - top),
                                                            abs(points[:, 2] - bottom)) < 0.6))
    if len(usable) == 0:
        raise ValueError("the feature profile does not intersect the front of the template")

    def anchor(z: float) -> int:
        delta = abs(points[usable, 2] - z) + 4 * np.maximum(7.5 - points[usable, 1], 0)
        return int(usable[np.argmin(delta)])

    top_index, bottom_index = anchor(top), anchor(bottom)

    def trace(start: int, end: int, direction: int) -> Cut:
        chain = [start]
        used = {start}
        if not neighbors[start]:
            raise ValueError("the feature section has no connected surface")
        next_point = min(neighbors[start], key=lambda i: direction * points[i, 2])
        while next_point not in used:
            if not 6.0 < points[next_point, 1] or not bottom - 0.45 < points[next_point, 2] < top + 0.45:
                break
            chain.append(next_point)
            used.add(next_point)
            if next_point == end:
                break
            adjacent = [i for i in neighbors[next_point] if i not in used]
            if not adjacent:
                break
            next_point = min(adjacent, key=lambda i: length(points[i] - points[chain[-1]]))
        rows = np.asarray(chain)
        return Cut(points[rows], edges[first[rows]], ratios[first[rows]])

    upper = trace(top_index, bottom_index, 1)
    return [upper, trace(bottom_index, top_index, -1)] if mouth else [upper]


def nearest_parameter(cut: Cut, parameters: Points, position: Points) -> float:
    start = cut.points[:-1, 1:]
    edge = np.diff(cut.points[:, 1:], axis=0)
    ratios = np.clip(np.sum((position - start) * edge, axis=1)
                     / np.maximum(np.sum(edge * edge, axis=1), 1e-16), 0, 1)
    index = np.argmin(length(start + ratios[:, None] * edge - position))
    return float(parameters[index] + ratios[index] * (parameters[index + 1] - parameters[index]))


# The relative parameters put a sample exactly on each margin and samples on both sides of it.
EYE_SAMPLES = np.asarray([3, 9, 14, 17, 18, 21, 27, 33, 36, 37, 43, 50, 53]) / 54
LIP_SAMPLES = np.asarray([3, 9, 15, 21, 25, 26, 29, 32, 40]) / 52
EYE_WEIGHTS = np.asarray([0.6, 2, 2.8, 5, 60, 5.5, 8.5, 4.5, 60, 5, 3, 1.9, 0.65])
LIP_WEIGHTS = np.asarray([1.2, 2.8, 4, 6, 8, 8, 6, 4, 1.5])


def feature_samples(neutral: Mesh, shape: Mesh, guide: FeatureGuide) -> tuple[Points, Points]:
    """Evaluate stock anatomical sections on the actual source vertex positions."""
    points, weights = [], []
    guide_parameter = np.linspace(0, 1, len(guide.eyelids))
    for side in (-1, 1):
        mirrored = Mesh(neutral.vertices * [side, 1, 1], neutral.triangles)
        for across in np.arange(1, 58, 2) / 58:
            x, uy, uz, ly, lz = (np.interp(across, guide_parameter, row) for row in guide.eyelids.T)
            section, = sections(mirrored, x, 4.54, 1.73, mouth=False)
            arc = section.parameters()
            upper = nearest_parameter(section, arc, np.array([uy, uz]))
            lower = nearest_parameter(section, arc, np.array([ly, lz]))
            if upper > lower - 0.01:
                midpoint = np.clip((upper + lower) * 0.5, 0.006, 0.994)
                upper, lower = midpoint - 0.005, midpoint + 0.005
            queries = np.interp(EYE_SAMPLES, [0, 1/3, 2/3, 1], [0, upper, lower, 1])
            points.append(section.sample(shape, arc, queries))
            weights.append(EYE_WEIGHTS)
    for across in np.linspace(-0.92, 0.92, 39):
        x = 0.009 + across * guide.lip_half_width
        upper, lower = sections(neutral, x, -0.84, -3.16, mouth=True)
        for section, direction in ((upper, 1), (lower, -1)):
            arc = section.parameters()
            margin = np.clip(arc[np.argmin(direction * section.points[:, 2])], 0.45, 0.95)
            queries = np.interp(LIP_SAMPLES, [0, 0.5, 1], [0, margin, 1])
            points.append(section.sample(shape, arc, queries))
            weights.append(LIP_WEIGHTS)
    return np.concatenate(points), np.concatenate(weights)


def barycentric(triangles: Points, points: Points) -> Points:
    a, b, c = triangles.transpose(1, 0, 2)
    u, v, offset = b - a, c - a, points - a
    uu, vv, uv = np.sum(u * u, axis=1), np.sum(v * v, axis=1), np.sum(u * v, axis=1)
    pu, pv = np.sum(offset * u, axis=1), np.sum(offset * v, axis=1)
    denominator = uu * vv - uv * uv
    good = denominator > 1e-30
    s = np.clip(np.divide(vv * pu - uv * pv, denominator, where=good, out=np.zeros_like(pu)), 0, 1)
    t = np.clip(np.divide(uu * pv - uv * pu, denominator, where=good, out=np.zeros_like(pv)), 0, 1)
    coordinates = np.c_[np.maximum(1 - s - t, 0), s, t]
    return coordinates / coordinates.sum(axis=1)[:, None]


def read_tri_uvs(path: Path, mesh: Mesh) -> tuple[Points, Indices]:
    data = path.read_bytes()
    magic, vertices, faces, quads, vertex_labels, surface_labels, uvs, flags, _, _, static, *_ = (
        struct.unpack_from("<8s14I", data))
    if (magic != b"FRTRI003" or not flags & 1 or uvs == 0 or quads or vertex_labels or surface_labels
            or vertices != len(mesh.vertices) or faces != len(mesh.triangles)):
        raise ValueError(f"expected an indexed, triangular UV map in {path}")
    start = 64 + 12 * (vertices + static)
    triangles = np.frombuffer(data, "<u4", faces * 3, start).reshape(-1, 3)
    offset = start + 12 * faces
    uv = np.frombuffer(data, "<f4", uvs * 2, offset).reshape(-1, 2)
    indices = np.frombuffer(data, "<u4", 3 * faces, offset + 8 * uvs).reshape(-1, 3)
    if (np.max(indices) >= uvs or not np.isfinite(uv).all()
            or not same_indexed_topology(mesh, Mesh(mesh.vertices, triangles))):
        raise ValueError(f"the UV map in {path} does not match the template")
    return uv[indices].astype(np.float64), triangles


def uv_correspondence(source: Mesh, source_neutral: Mesh, target: Mesh, selected: Indices,
                      source_tri: Path, target_tri: Path) -> Points:
    source_uv, source_faces = read_tri_uvs(source_tri, source_neutral)
    target_uv, target_faces = read_tri_uvs(target_tri, target)
    # Stock depth breaks ties between different surfaces at nearly coincident UVs.
    depth = 0.0075
    uv_vertices = np.c_[source_uv.reshape(-1, 2), depth * source_neutral.vertices[source_faces.ravel(), 1]]
    uv_faces = np.arange(len(uv_vertices)).reshape(-1, 3)
    coordinates = np.zeros((len(target.vertices), 2))
    coordinates[target_faces.ravel()] = target_uv.reshape(-1, 2)
    query = np.c_[coordinates[selected], depth * target.vertices[selected, 1]]
    closest, cells = Surface(Mesh(uv_vertices, uv_faces)).closest(query)
    weights = barycentric(uv_vertices[uv_faces[cells]], closest)
    return np.sum(source.vertices[source_faces[cells]] * weights[:, :, None], axis=1)


def fit_features(source: Mesh, source_neutral: Mesh, target: Mesh, base: Mesh,
                 source_guide: FeatureGuide, target_guide: FeatureGuide,
                 source_tri: Path, target_tri: Path) -> Mesh:
    """Extend feature correspondences smoothly over the surrounding template vertices."""
    welded = weld(target)
    vertices = welded.mesh.vertices
    first = np.unique(welded.indices, return_index=True)[1]
    original = base.vertices[first]
    laplacian = spatial_laplacian(welded.graph, 0.30)
    x, y, z = vertices.T
    eyes = np.hypot((np.abs(x) - 2.35) / 1.58, (z - 3.19) / 1.46)
    mouth = np.hypot(x / 2.35, (z + 1.98) / 1.22)
    eye_patch = smooth_step((1.35 - eyes) / 0.55) * smooth_step((y - 6) / 0.65)
    lip_patch = smooth_step((1.35 - mouth) / 0.52) * smooth_step((y - 7.5) / 0.7)
    patch = np.maximum(eye_patch, lip_patch)

    if source_guide.uv_group and source_guide.uv_group == target_guide.uv_group:
        selected = np.flatnonzero(patch)
        mapped = uv_correspondence(source, source_neutral, target, first[selected], source_tri, target_tri)
        desired = original.copy()
        desired[selected] += patch[selected, None] * (mapped - desired[selected])
        system = (eye(len(vertices)) + 0.34 * laplacian).tocsc()
        smooth = spsolve(system, desired - vertices)
        result = original + patch[:, None] * (vertices + smooth - original)
    else:
        goal, _ = feature_samples(source_neutral, source, source_guide)
        samples, confidence = feature_samples(target, target, target_guide)
        hits, faces = Surface(welded.mesh).closest(samples)
        corners = welded.mesh.triangles[faces]
        ratios = barycentric(vertices[corners], hits)
        strength = np.sqrt(confidence)
        rows = np.repeat(np.arange(len(samples)), 3)
        controls = coo_matrix(((strength[:, None] * ratios).ravel(), (rows, corners.ravel())),
                              shape=(len(samples), len(vertices))).tocsr()
        fidelity = 0.17 + 6 * (1 - patch) ** 2
        system = (diags(fidelity) + 1.26 * laplacian + controls.T @ controls).tocsc()
        rhs = fidelity[:, None] * (original - vertices) + controls.T @ (strength[:, None] * (goal - hits))
        smooth = vertices + spsolve(system, rhs)
        # Preserve the whole-head fit wherever the local system has no support.
        result = original + smooth_step(patch / 0.6)[:, None] * (smooth - original)
    return Mesh(result[welded.indices], target.triangles)


def refine_feature_depth(source: Mesh, target: Mesh, fitted: Mesh) -> Mesh:
    """Recover skin relief along the front axis while keeping the registered margins in place."""
    welded = weld(target)
    first = np.unique(welded.indices, return_index=True)[1]
    vertices = fitted.vertices[first]
    x, y, z = vertices.T
    eyes = np.hypot((np.abs(x) - 2.42) / 1.45, (z - 3.46) / 1.42)
    lips = np.hypot(x / 2.10, (z + 2.03) / 0.98)
    patch = smooth_step((1.4 - np.minimum(eyes, lips)) / 0.65) * smooth_step((y - 7.2) / 0.8)
    selected = np.flatnonzero(patch)
    if len(selected) == 0:
        return fitted

    normals = vertex_normals(welded.mesh.triangles, vertices)

    surface = Surface(source)
    closest, cells = surface.closest(vertices[selected])
    n = surface.normals[cells]
    offset = closest - vertices[selected]
    agreement = np.sum(n * normals[selected], axis=1)
    evidence = (smooth_step((agreement - 0.68) / 0.25)
                * smooth_step((n[:, 1] - 0.42) / 0.44)
                * smooth_step((normals[selected, 1] - 0.32) / 0.5)
                * smooth_step((0.36 - length(offset)) / 0.2))
    # Restrict the refinement to nearby, forward-facing skin on both meshes.
    depth = np.zeros(len(vertices))
    weight = np.zeros(len(vertices))
    weight[selected] = evidence * patch[selected]
    depth[selected] = np.clip(np.sum(n * offset, axis=1) / np.maximum(n[:, 1], 0.42), -0.18, 0.18)
    system = (diags(1.8 + 12 * weight) + 0.52 * spatial_laplacian(welded.graph, 0.30)).tocsc()
    vertices[:, 1] += patch * spsolve(system, 16 * weight * depth)
    return Mesh(vertices[welded.indices], target.triangles)
