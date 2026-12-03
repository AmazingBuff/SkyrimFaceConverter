"""Register one indexed head surface to another in a common coordinate frame."""

from __future__ import annotations

from dataclasses import dataclass
from pathlib import Path

import numpy as np
from numpy.typing import NDArray
from scipy.interpolate import RBFInterpolator
from scipy.sparse import coo_matrix, csr_matrix, diags, eye
from scipy.sparse.csgraph import dijkstra
from scipy.sparse.linalg import factorized
from vtkmodules.util.numpy_support import numpy_to_vtk, numpy_to_vtkIdTypeArray
from vtkmodules.vtkCommonCore import reference, vtkPoints
from vtkmodules.vtkCommonDataModel import vtkCellArray, vtkPolyData, vtkStaticCellLocator

Points = NDArray[np.float64]
Indices = NDArray[np.int64]
Mask = NDArray[np.bool_]


@dataclass(frozen=True)
class Mesh:
    vertices: Points
    triangles: Indices


@dataclass(frozen=True)
class Frame:
    linear: Points
    origin: Points

    def to_shared(self, mesh: Mesh) -> Mesh:
        return Mesh(mesh.vertices @ self.linear + self.origin, mesh.triangles)

    def from_shared(self, points: Points) -> Points:
        return (points - self.origin) @ np.linalg.inv(self.linear)


@dataclass(frozen=True)
class WeldedMesh:
    mesh: Mesh
    indices: Indices
    graph: csr_matrix
    boundary: Indices


def read_obj(path: Path) -> Mesh:
    vertices = []
    triangles = []
    for line in path.read_text(encoding="utf-8-sig").splitlines():
        tokens = line.split("#", 1)[0].split()
        if not tokens:
            continue
        if tokens[0] == "v" and len(tokens) >= 4:
            vertices.append([float(x) for x in tokens[1:4]])
        if tokens[0] == "f":
            if len(tokens) != 4:
                raise ValueError(f"{path} contains a non-triangular face")
            face = [int(token.split("/")[0]) for token in tokens[1:]]
            if 0 in face:
                raise ValueError(f"{path} contains a zero vertex index")
            triangles.append([x - 1 if x > 0 else len(vertices) + x for x in face])
    v = np.asarray(vertices, dtype=np.float64)
    f = np.asarray(triangles, dtype=np.int64)
    if v.ndim != 2 or not np.isfinite(v).all() or f.ndim != 2 or f.min() < 0 or f.max() >= len(v):
        raise ValueError(f"invalid indexed surface in {path}")
    return Mesh(v, f)


def write_obj(path: Path, mesh: Mesh) -> None:
    with path.open("x", encoding="ascii") as stream:
        np.savetxt(stream, mesh.vertices, fmt="v %.17g %.17g %.17g")
        np.savetxt(stream, mesh.triangles + 1, fmt="f %d %d %d")


def same_indexed_topology(first: Mesh, second: Mesh) -> bool:
    if len(first.vertices) != len(second.vertices) or len(first.triangles) != len(second.triangles):
        return False

    def ordered_triangles(mesh: Mesh) -> Indices:
        faces = np.sort(mesh.triangles, axis=1)
        return faces[np.lexsort((faces[:, 2], faces[:, 1], faces[:, 0]))]

    return np.array_equal(ordered_triangles(first), ordered_triangles(second))


def align(source: Points, reference_points: Points) -> Frame:
    left_center = source.mean(axis=0)
    right_center = reference_points.mean(axis=0)
    centered = source - left_center
    if min(np.linalg.matrix_rank(centered), np.linalg.matrix_rank(reference_points - right_center)) < 2:
        raise ValueError("alignment landmarks must span at least two directions")
    u, singular, vt = np.linalg.svd(centered.T @ (reference_points - right_center))
    rotation = np.eye(3)
    if np.linalg.det(u @ vt) < 0:
        rotation[2, 2] = -1
    scale = (singular @ np.diag(rotation)) / np.sum(centered * centered)
    matrix = scale * u @ rotation @ vt
    return Frame(matrix, right_center - left_center @ matrix)


def length(points: Points) -> Points:
    return np.linalg.norm(points, axis=-1)


def smooth_step(points: Points) -> Points:
    x = np.clip(points, 0, 1)
    return x * x * (3 - 2 * x)


def weld(mesh: Mesh) -> WeldedMesh:
    vertices, inverse = np.unique(mesh.vertices, axis=0, return_inverse=True)
    faces = inverse[mesh.triangles]
    edges = np.sort(np.concatenate([faces[:, [0, 1]], faces[:, [1, 2]], faces[:, [0, 2]]]), axis=1)
    edges, counts = np.unique(edges[edges[:, 0] != edges[:, 1]], return_counts=True, axis=0)
    graph = coo_matrix((length(vertices[edges[:, 0]] - vertices[edges[:, 1]]), tuple(edges.T)),
                       shape=(len(vertices), len(vertices))).tocsr()
    return WeldedMesh(Mesh(vertices, faces), inverse, graph + graph.T, np.unique(edges[counts == 1]))


def slice_contour(mesh: Mesh, height: float, angles: Points) -> tuple[Points, Mask]:
    """Get the exterior radial intersections of a transverse head section."""
    q = mesh.vertices[mesh.triangles]
    signs = q[:, :, 2] > height
    count = np.count_nonzero(signs, axis=1)
    q, signs = q[(count == 1) | (count == 2)], signs[(count == 1) | (count == 2)]
    segment_points = np.empty((len(q), 2, 2))
    count = np.zeros(len(q), dtype=np.int64)
    for i, j in ((0, 1), (1, 2), (2, 0)):
        ix = np.flatnonzero(signs[:, i] != signs[:, j])
        a, b = q[ix, i], q[ix, j]
        t = (height - a[:, 2]) / (b[:, 2] - a[:, 2])
        segment_points[ix, count[ix]] = a[:, :2] + t[:, None] * (b[:, :2] - a[:, :2])
        count[ix] += 1

    center = np.array([0.0, 2.45])
    start = segment_points[:, 0] - center
    edge = segment_points[:, 1] - segment_points[:, 0]
    result = np.zeros((len(angles), 3))
    found = np.zeros(len(angles), dtype=bool)
    for index, angle in enumerate(angles):
        direction = np.array([np.sin(angle), np.cos(angle)])
        divisor = edge[:, 0] * direction[1] - edge[:, 1] * direction[0]
        ratio = np.divide(-(start[:, 0] * direction[1] - start[:, 1] * direction[0]), divisor,
                          out=np.full(len(edge), -2.0), where=np.abs(divisor) > 1e-10)
        hit = (start + ratio[:, None] * edge) @ direction
        valid = (ratio >= -1e-7) & (ratio <= 1 + 1e-7) & (hit > 0)
        if np.any(valid):
            result[index, :2] = center + direction * np.max(hit[valid])
            result[index, 2] = height
            found[index] = True
    return result, found


def fit_controls(source: Mesh, target: Mesh, source_marks: dict[str, int],
                 target_marks: dict[str, int], pins: Points) -> RBFInterpolator:
    names = sorted(source_marks.keys() & target_marks.keys())
    src = [source.vertices[[source_marks[name] for name in names]]]
    dst = [target.vertices[[target_marks[name] for name in names]]]
    smoothing = [np.full(len(names), 0.045)]
    src_chin = source.vertices[source_marks["chin"], 2]
    dst_chin = target.vertices[target_marks["chin"], 2]
    src_height = np.max(source.vertices[:, 2]) - src_chin
    dst_height = np.max(target.vertices[:, 2]) - dst_chin
    for level in (0.055, 0.11, 0.18, 0.25, 0.34, 0.43, 0.53, 0.63, 0.74, 0.84, 0.92, 0.97):
        if level > 0.52:
            degrees = np.arange(0, 360, 30)
        elif level < 0.30:
            degrees = np.array([38, 58, 80, 104, 130, 156, 180, 204, 230, 256, 280, 302, 322])
        else:
            degrees = np.array([45, 70, 95, 120, 150, 180, 210, 240, 265, 290, 315])
        angles = np.deg2rad(degrees)
        a, a_valid = slice_contour(source, src_chin + level * src_height, angles)
        b, b_valid = slice_contour(target, dst_chin + level * dst_height, angles)
        valid = a_valid & b_valid
        src.append(a[valid])
        dst.append(b[valid])
        smoothing.append(np.full(np.count_nonzero(valid), 0.45))
    src.append(pins)
    dst.append(pins)
    smoothing.append(np.full(len(pins), 0.03))
    controls = np.concatenate(dst)
    return RBFInterpolator(controls, np.concatenate(src) - controls,
                           kernel="thin_plate_spline", smoothing=np.concatenate(smoothing))


def triangle_normals(points: Points) -> Points:
    return np.cross(points[..., 1, :] - points[..., 0, :], points[..., 2, :] - points[..., 0, :])


def vertex_normals(triangles: Indices, points: Points) -> Points:
    area = triangle_normals(points[triangles])
    normals = np.zeros_like(points)
    for corner in triangles.T:
        np.add.at(normals, corner, area)
    return normals / np.maximum(length(normals), 1e-12)[:, None]


class Surface:
    def __init__(self, mesh: Mesh) -> None:
        vertices = vtkPoints()
        vertices.SetData(numpy_to_vtk(np.ascontiguousarray(mesh.vertices), deep=True))
        faces = vtkCellArray()
        faces.SetData(numpy_to_vtkIdTypeArray(np.arange(0, 3 * len(mesh.triangles) + 1, 3, dtype=np.int64),
                                            deep=True),
                      numpy_to_vtkIdTypeArray(np.ascontiguousarray(mesh.triangles.ravel()), deep=True))
        self.mesh = vtkPolyData()
        self.mesh.SetPoints(vertices)
        self.mesh.SetPolys(faces)
        self.locator = vtkStaticCellLocator()
        self.locator.SetDataSet(self.mesh)
        self.locator.BuildLocator()
        normals = triangle_normals(mesh.vertices[mesh.triangles])
        self.normals = normals / np.maximum(length(normals), 1e-12)[:, None]

    def closest(self, points: Points) -> tuple[Points, Indices]:
        closest = np.empty_like(points)
        indices = np.empty(len(points), dtype=np.int64)
        hit = [0.0, 0.0, 0.0]
        cell, sub, distance = reference(0), reference(0), reference(0.0)
        for index, point in enumerate(points):
            self.locator.FindClosestPoint(point, hit, cell, sub, distance)
            if int(cell) < 0:
                raise ValueError("could not locate the nearest point on the source surface")
            closest[index] = hit
            indices[index] = int(cell)
        return closest, indices


def spatial_laplacian(graph: csr_matrix, reach: float) -> csr_matrix:
    adjacency = graph.copy()
    adjacency.data[:] = np.minimum((reach / np.maximum(adjacency.data, 1e-6)) ** 2, 160)
    return diags(np.asarray(adjacency.sum(axis=1)).ravel()) - adjacency


def neck_influence(welded: WeldedMesh, chin_height: float) -> Points:
    boundary = welded.boundary
    neck = boundary[welded.mesh.vertices[boundary, 2] < chin_height - 0.5]
    if len(neck) < 8:
        raise ValueError("could not identify the lower neck boundary")
    distance = dijkstra(welded.graph, indices=neck, min_only=True)
    return smooth_step(distance / 2.15)


def wrap(source: Mesh, target: Mesh, source_marks: dict[str, int],
         target_marks: dict[str, int], refinement: float) -> tuple[Mesh, Mask]:
    welded = weld(target)
    vertices, faces = welded.mesh.vertices, welded.mesh.triangles
    influence = neck_influence(welded, target.vertices[target_marks["chin"], 2])[:, None]
    field = fit_controls(source, target, source_marks, target_marks, vertices[influence[:, 0] == 0])
    initial = vertices + field(vertices) * influence
    current = initial.copy()
    surface = Surface(source)
    solve = factorized((eye(len(vertices)) + 1.5 * spatial_laplacian(welded.graph, 0.30)).tocsc())
    for _ in range(3):
        hit, cells = surface.closest(current)
        normals = vertex_normals(faces, current)
        delta = hit - current
        cosine = np.sum(normals * surface.normals[cells], axis=1)
        confidence = smooth_step((cosine + 0.15) / 0.70) * smooth_step((1.55 - length(delta)) / 0.45)
        delta *= confidence[:, None] * influence
        current += 0.82 * solve(delta) * influence
    result = initial + refinement * (current - initial)
    return Mesh(result[welded.indices], target.triangles), (influence[:, 0] == 0)[welded.indices]
